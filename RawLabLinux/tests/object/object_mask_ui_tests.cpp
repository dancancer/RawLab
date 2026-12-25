#include "../ai_test_support.h"
#include "object_test_support.h"

#include "Bridge/DevelopController.h"
#include "Bridge/ObjectMask/ObjectMaskController.h"
#include "Bridge/SubjectMask/SubjectMaskController.h"
#include "Viewport/LocalToolsOverlayItem.h"
#include "Viewport/LocalToolsProjection.h"
#include "Viewport/ObjectSelectOverlay.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>

using namespace ai_test;
using object_test::BrightObjectCore;
using rawlab::DevelopController;
using rawlab::LocalToolsController;
using rawlab::LocalToolsOverlayItem;
using rawlab::ObjectMaskController;
using rawlab::ObjectMaskFailure;
using rawlab::ObjectMaskServices;
using rawlab::ObjectSelectOverlay;
using rawlab::ObjectSelectState;

namespace {

// 亮块位置（与 Mac ObjectMaskChecks.swift 一致：240x160 图上 x 30..90, y 20..60）
const QRectF kBrightBox(26.0 / 240.0, 16.0 / 160.0, 68.0 / 240.0, 48.0 / 160.0);
const QPointF kBrightCenter(60.0 / 240.0, 40.0 / 160.0);
const QPointF kDarkPoint(180.0 / 240.0, 120.0 / 160.0);

bool waitForPhoto(DevelopController& ctrl) {
    return QTest::qWaitFor([&] {
        return !ctrl.busy() && ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.worker().waitForIdle(0);
    }, 20000);
}

QQuickItem* findVisualItem(QQuickItem* root, const QString& name) {
    if (root == nullptr || root->objectName() == name) return root;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* hit = findVisualItem(child, name)) return hit;
    }
    return nullptr;
}

bool containsHan(const QString& text) {
    return std::any_of(text.begin(), text.end(), [](QChar ch) { return ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF; });
}

void collectTextItems(QQuickItem* item, QList<QQuickItem*>& out) {
    if (!item || !item->isVisible()) return;
    if (item->property("text").typeId() == QMetaType::QString && !item->property("text").toString().isEmpty()) out.append(item);
    for (QQuickItem* child : item->childItems()) collectTextItems(child, out);
}

QRectF findPixelArea(const QImage& image, const std::function<bool(QRgb)>& pred) {
    const QImage rgba = image.convertToFormat(QImage::Format_RGBA8888);
    int left = rgba.width(), right = -1, top = rgba.height(), bottom = -1;
    for (int y = 0; y < rgba.height(); ++y) {
        const uchar* line = rgba.constScanLine(y);
        for (int x = 0; x < rgba.width(); ++x) {
            const QRgb px = qRgba(line[x * 4 + 0], line[x * 4 + 1], line[x * 4 + 2], line[x * 4 + 3]);
            if (pred(px)) {
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
        }
    }
    if (right < left || bottom < top) return {};
    return QRectF(
        static_cast<double>(left) / rgba.width(),
        static_cast<double>(top) / rgba.height(),
        static_cast<double>(right - left + 1) / rgba.width(),
        static_cast<double>(bottom - top + 1) / rgba.height()
    );
}

struct ObjectWindow {
    ObjectWindow() {
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine, [this](const QList<QQmlError>& list) {
            warnings += list;
        });
        engine.loadFromModule("RawLabLinux", "Main");
        window = engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        if (!window) return;
        ctrl = window->property("controller").value<DevelopController*>();
        lt = ctrl->localTools();
        localOverlay = window->findChild<LocalToolsOverlayItem*>(QStringLiteral("localToolsOverlayItem"));
        objectOverlay = window->findChild<ObjectSelectOverlay*>(QStringLiteral("objectSelectOverlay"));
        ctrl->setDataDir(tmp.filePath(QStringLiteral("data")));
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
        ObjectMaskServices svc;
        svc.core = core;
        svc.settleDelayMs = settleMs;
        svc.slowDelayMs = 40;
        svc.writeRetryMs = 30;
        lt->object()->setServices(std::move(svc));
    }

    ObjectMaskController& obj() const { return *lt->object(); }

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
            return obj().isOpen() && obj().state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw);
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
    DevelopController* ctrl = nullptr;
    LocalToolsController* lt = nullptr;
    LocalToolsOverlayItem* localOverlay = nullptr;
    ObjectSelectOverlay* objectOverlay = nullptr;
    bool ready = false;
};

}  // namespace

class ObjectMaskUiTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        shots_ = qEnvironmentVariable("RAWLAB_OBJECT_SCREENSHOT_DIR");
        QVERIFY(cache_.isValid());
        qputenv("XDG_CACHE_HOME", cache_.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", cache_.path().toUtf8());
    }
    void init() { QLocale::setDefault(QLocale(QStringLiteral("zh_CN"))); }

    // 设计第 10 节 + ObjectMaskChecks::objectFlowChecks
    void flowClickDoesNotPaintAndDoneWaitsForSlider() {
        ObjectWindow w;
        QVERIFY(w.ready);
        // 先放一个图像蒙版层，确认选中图像蒙版与未选中图层时工具内点击都不会画出一笔
        std::vector<uint8_t> px(64 * 48, 255u);
        QVERIFY(w.lt->addSubjectLayer(object_test::encodeRaster(px, 64, 48, QStringLiteral("fake/subject/1"))));
        QVERIFY(waitForPhoto(*w.ctrl));
        const auto beforeStack = w.lt->maskStack();
        const int beforeSteps = w.ctrl->undoCount();

        for (bool hasSelectedLayer : {true, false}) {
            if (!hasSelectedLayer) w.lt->setSelectedLayerIndex(-1);
            QVERIFY(w.openTool());
            QVERIFY(!w.localOverlay->isVisible());
            QVERIFY(w.objectOverlay->isVisible());
            QVERIFY(!w.visible("subjectSelectRow"));
            w.clickSource(kBrightCenter);
            QTRY_VERIFY(w.obj().state().selection().has_value());
            QTRY_VERIFY(!w.obj().overlayImage().isNull());
            QVERIFY(w.lt->maskStack() == beforeStack);
            QCOMPARE(w.ctrl->undoCount(), beforeSteps);
            QVERIFY(w.click("objectCancelButton"));
            QVERIFY(!w.obj().isOpen());
            QVERIFY(w.lt->maskStack() == beforeStack);
            QCOMPARE(w.ctrl->undoCount(), beforeSteps);
            QVERIFY(w.visible("subjectSelectRow"));
        }

        // 修边缘中途按两次完成，同时拖动滑块：必须等滑块手势结束后才写入且只写一次、一步撤销
        QVERIFY(w.openTool());
        QVERIFY(!w.lt->subject()->canSelect() && !w.obj().canSelect());
        auto refineGate = w.core->hold("refine");
        w.dragSource(kBrightBox);
        QTRY_VERIFY(!w.core->calls().empty() && w.core->calls().back() == "refine");
        QVERIFY(w.click("objectDoneButton"));
        w.obj().finish();
        QCOMPARE(w.text("objectHintText"), QStringLiteral("正在处理边缘…"));
        w.ctrl->setContrast(0.2, true);
        refineGate->release();
        QTest::qWait(250);
        QCOMPARE(w.layers().size(), size_t{1});  // 滑块手势未结束，等待写入
        w.ctrl->setContrast(0.2, false);
        QTRY_VERIFY(!w.obj().isOpen());
        QCOMPARE(w.layers().size(), size_t{2});
        QCOMPARE(QString::fromStdString(w.layers()[1].name), QStringLiteral("物体"));
        QCOMPARE(w.lt->selectedLayerIndex(), 1);
        QCOMPARE(w.ctrl->undoCount(), beforeSteps + 2);
        QVERIFY(w.layers()[1].components[0].raster->json.value(QStringLiteral("source")).toString().endsWith(QStringLiteral(";lens=off")));
        QTRY_VERIFY(!w.core->calls().empty() && w.core->calls().back() == "idle");
        // 一步撤销刚好撤掉「物体」层，保留对比度调整
        w.ctrl->undo();
        QCOMPARE(w.layers().size(), size_t{1});
        QVERIFY(std::abs(w.ctrl->contrast() - 0.2) < 1e-4);
        QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
    }

    // 工具开着时动过滑块，「选择主体」读到的是不能按；取消后要马上恢复
    void subjectButtonComesBackAfterCancel() {
        ObjectWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.openTool());
        w.ctrl->setExposureEv(0.3);
        QVERIFY(waitForPhoto(*w.ctrl));
        QVERIFY(!w.item("selectSubjectButton")->isEnabled());
        QVERIFY(w.click("objectCancelButton"));
        QVERIFY(!w.obj().isOpen());
        QVERIFY(w.item("selectSubjectButton")->isEnabled());
    }

    // ObjectMaskChecks::objectGestureChecks
    void gesturesEscapeSpaceSmallBoxOutsidePointsAndLowMemory() {
        ObjectWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.openTool());

        // 1. 第一次 Escape 只取消正在拖动的框，工具保持打开
        w.dragSource(kBrightBox, false);
        QVERIFY(w.objectOverlay->dragging());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QVERIFY(!w.objectOverlay->dragging() && w.obj().isOpen() && !w.obj().canStepBack());
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, w.sourceScenePoint(kBrightCenter));
        QVERIFY(!w.obj().canStepBack());

        // 2. 太小的框（高 < 24px）被忽略
        const QPoint smallStart = w.outputScenePoint({0.2, 0.2});
        const QPoint smallEnd(smallStart.x() + 80, smallStart.y() + 10);
        w.dragScene(smallStart, smallEnd);
        QVERIFY(!w.obj().canStepBack());

        // 3. 空格平移时不画框
        QTest::keyPress(w.window, Qt::Key_Space);
        QTRY_VERIFY(w.objectOverlay->spacePanActive());
        w.dragSource(kBrightBox);
        QTest::keyRelease(w.window, Qt::Key_Space);
        QTRY_VERIFY(!w.objectOverlay->spacePanActive());
        QVERIFY(!w.obj().canStepBack());

        // 4. 从照片外面拖进照片内，框裁到照片边（留白 32 px 确保起笔点在画布内、照片外）
        w.ctrl->setCanvasMargin(32.0);
        (void)w.window->grabWindow();
        QTRY_VERIFY(w.objectOverlay->imageBounds().left() >= 20.0 && w.objectOverlay->imageBounds().top() >= 20.0);
        const QRectF margined = w.objectOverlay->imageBounds();
        const QPoint outside = w.objectOverlay->mapToScene({margined.left() - 16.0, margined.top() - 16.0}).toPoint();
        const QPoint inside = w.outputScenePoint({0.45, 0.55});
        w.dragScene(outside, inside);
        QVERIFY(w.obj().state().prompt().box.has_value());
        QCOMPARE(w.obj().state().prompt().box->left(), 0.0);
        QCOMPARE(w.obj().state().prompt().box->top(), 0.0);
        w.ctrl->setCanvasMargin(0.0);
        (void)w.window->grabWindow();

        // 5. 画框选亮块 -> 快点两下变两点 -> 点已有点删点 -> 点选区内加去点 -> 新框 -> 退一步找回
        w.dragSource(kBrightBox);
        const auto savedBox = w.obj().state().prompt().box;
        QTRY_VERIFY(!w.obj().state().isFinding() && w.obj().state().selection().has_value());
        w.clickSource(kDarkPoint);
        w.clickSource({0.6, 0.2});
        QCOMPARE(w.obj().state().prompt().points.size(), size_t{2});
        QVERIFY(w.obj().state().prompt().points[0].add && w.obj().state().prompt().points[1].add);

        // 在第一个点 5 px 内点击 -> 删掉该点
        const QPoint nearDark = w.sourceScenePoint(kDarkPoint) + QPoint(5, 0);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, nearDark);
        QCOMPARE(w.obj().state().prompt().points.size(), size_t{1});
        QVERIFY(std::abs(w.obj().state().prompt().points[0].x - 0.6) < 0.02);

        // 点亮块内 -> 去点 (add == false)
        w.clickSource(kBrightCenter);
        QCOMPARE(w.obj().state().prompt().points.size(), size_t{2});
        QVERIFY(!w.obj().state().prompt().points[1].add);

        // 画新框重新开始，再退一步找回旧框和两点
        w.dragSource(QRectF(0.5, 0.5, 0.3, 0.3));
        QVERIFY(w.obj().state().prompt().points.empty());
        QVERIFY(w.obj().state().prompt().box != savedBox);
        QVERIFY(w.click("objectStepBackButton"));
        QVERIFY(w.obj().state().prompt().box == savedBox);
        QCOMPARE(w.obj().state().prompt().points.size(), size_t{2});
        QTRY_VERIFY(!w.obj().state().isFinding());

        // 6. 低内存：步骤和选区都留着，补点继续
        w.obj().handleLowMemory();
        QCOMPARE(w.obj().state().prompt().points.size(), size_t{2});
        QVERIFY(w.obj().state().selection().has_value());
        w.clickSource({0.9, 0.9});
        QTRY_VERIFY(!w.obj().state().isFinding() && w.obj().state().prompt().points.size() == 3u);
        QVERIFY(w.click("objectCancelButton"));
    }

    // 三处 Undo 入口（Ctrl+Z、工具栏、编辑菜单）、Return 完成、按钮不留焦点
    void allThreeUndoEntriesReturnKeyAndNoFocusLeak() {
        ObjectWindow w;
        QVERIFY(w.ready);
        w.ctrl->setContrast(0.25, false);
        QVERIFY(waitForPhoto(*w.ctrl));
        QVERIFY(w.openTool());

        // 点完“选择物体”后，焦点绝不留在按钮上：按 Return 不会重开/报错，按 Space 正常触发画布平移
        w.clickSource(kBrightCenter);
        QTRY_VERIFY(w.obj().state().selection().has_value());
        w.clickSource(kDarkPoint);
        w.clickSource({0.6, 0.2});
        QCOMPARE(w.obj().state().prompt().points.size(), size_t{3});

        // 1. Ctrl+Z 退一步
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.obj().state().prompt().points.size(), size_t{2});
        // 2. 工具栏撤销按钮退一步
        QVERIFY(w.click("undoToolbarButton"));
        QCOMPARE(w.obj().state().prompt().points.size(), size_t{1});
        // 3. 编辑菜单撤销项退一步
        QObject* undoMenu = w.window->findChild<QObject*>(QStringLiteral("undoMenuItem"));
        QVERIFY(undoMenu != nullptr);
        QVERIFY(undoMenu->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(undoMenu, "triggered"));
        QVERIFY(!w.obj().canStepBack());
        QVERIFY(std::abs(w.ctrl->contrast() - 0.25) < 1e-4);

        // 工具内已无步骤时，再按撤销回到照片调整，且工具保持打开
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(std::abs(w.ctrl->contrast()) < 1e-4 && w.obj().isOpen());

        // 无选区时按 Return 不做任何事
        QTest::keyClick(w.window, Qt::Key_Return);
        QVERIFY(w.obj().isOpen());

        // 选中后再点一次退一步按钮（确保不留焦点），然后重选并按 Return 完成写入
        w.clickSource(kBrightCenter);
        QTRY_VERIFY(w.obj().state().selection().has_value());
        QVERIFY(w.click("objectStepBackButton"));
        QVERIFY(!w.obj().canStepBack());
        w.clickSource(kBrightCenter);
        QTRY_VERIFY(w.obj().state().selection().has_value());
        QTest::keyClick(w.window, Qt::Key_Return);
        QTRY_VERIFY(!w.obj().isOpen());
        QCOMPARE(w.layers().size(), size_t{1});
    }

    // ObjectMaskChecks::objectGeometryChecks：300% 缩放、裁剪+90度旋转+镜像、拉直+透视+300% 缩放
    void geometryAndZoomCoordinatesMatchRenderedBrightObject() {
        ObjectWindow w;
        QVERIFY(w.ready);

        struct Case {
            const char* name;
            std::function<void()> apply;
            double zoom;
        };
        const Case cases[] = {
            {"300% zoom", [&] {}, 3.0},
            {"crop + 90 deg + mirror", [&] {
                w.ctrl->setCropRect(0.05, 0.05, 0.7, 0.8, false);
                w.ctrl->rotateRight90();
                w.ctrl->toggleFlipHorizontal();
            }, 1.0},
            {"straighten + perspective + 300% zoom", [&] {
                w.ctrl->resetGeometry();
                w.ctrl->setCropRect(0.02, 0.02, 0.9, 0.9, false);
                w.ctrl->setStraightenDegrees(-4.0, false);
                w.ctrl->setPerspectiveHorizontal(15.0, false);
            }, 3.0},
        };

        for (const auto& tc : cases) {
            tc.apply();
            QVERIFY2(waitForPhoto(*w.ctrl), tc.name);
            if (tc.zoom > 1.0) w.ctrl->setZoomScale(tc.zoom);
            else if (!w.ctrl->fitMode()) w.ctrl->toggleFitActual();
            (void)w.window->grabWindow();
            QTest::qWait(40);

            QVERIFY2(w.openTool(), tc.name);
            // 从真实渲染管线得到亮块在成片坐标系里的区域：我们通过将亮块四角投影到成片坐标来点击和画框
            const QPointF p0 = rawlab::viewport::sourceNormToCanvas(w.ctrl, w.objectOverlay->imageBounds(), 30.0 / 240.0, 20.0 / 160.0);
            const QPointF p1 = rawlab::viewport::sourceNormToCanvas(w.ctrl, w.objectOverlay->imageBounds(), 90.0 / 240.0, 20.0 / 160.0);
            const QPointF p2 = rawlab::viewport::sourceNormToCanvas(w.ctrl, w.objectOverlay->imageBounds(), 90.0 / 240.0, 60.0 / 160.0);
            const QPointF p3 = rawlab::viewport::sourceNormToCanvas(w.ctrl, w.objectOverlay->imageBounds(), 30.0 / 240.0, 60.0 / 160.0);
            const QRectF bounds = w.objectOverlay->imageBounds();
            const double minX = (std::min({p0.x(), p1.x(), p2.x(), p3.x()}) - bounds.x()) / bounds.width();
            const double maxX = (std::max({p0.x(), p1.x(), p2.x(), p3.x()}) - bounds.x()) / bounds.width();
            const double minY = (std::min({p0.y(), p1.y(), p2.y(), p3.y()}) - bounds.y()) / bounds.height();
            const double maxY = (std::max({p0.y(), p1.y(), p2.y(), p3.y()}) - bounds.y()) / bounds.height();
            const QRectF shownOut(minX, minY, maxX - minX, maxY - minY);

            w.clickOutput(shownOut.center());
            QTRY_VERIFY2(!w.obj().state().isFinding() && w.obj().state().selection().has_value(), tc.name);
            QTRY_VERIFY2(!w.obj().overlayImage().isNull(), tc.name);
            const QRectF area = findPixelArea(w.obj().overlayImage(), [](QRgb px) { return qAlpha(px) > 70; });
            QVERIFY2(std::abs(area.left() - shownOut.left()) < 0.03 && std::abs(area.right() - shownOut.right()) < 0.03 &&
                     std::abs(area.top() - shownOut.top()) < 0.03 && std::abs(area.bottom() - shownOut.bottom()) < 0.03,
                     qPrintable(QStringLiteral("%1: overlay (%2,%3,%4,%5) vs expected (%6,%7,%8,%9)")
                                    .arg(QLatin1String(tc.name))
                                    .arg(area.left()).arg(area.top()).arg(area.right()).arg(area.bottom())
                                    .arg(shownOut.left()).arg(shownOut.top()).arg(shownOut.right()).arg(shownOut.bottom())));

            w.dragOutput(shownOut);
            QTRY_VERIFY2(!w.obj().state().isFinding() && w.obj().state().selection().has_value(), tc.name);
            QVERIFY2(w.obj().state().prompt().box.has_value(), tc.name);
            const QRectF prompted = w.obj().state().prompt().box->adjusted(-0.02, -0.02, 0.02, 0.02);
            QVERIFY2(prompted.contains(QRectF(30.0 / 240.0, 20.0 / 160.0, 60.0 / 240.0, 40.0 / 160.0)), tc.name);
            QVERIFY(w.click("objectCancelButton"));
        }
        w.ctrl->resetGeometry();
        if (!w.ctrl->fitMode()) w.ctrl->toggleFitActual();
    }

    // 离开方式、迟到结果、各种提示、selectsOnlyObjects 镜头提醒
    void leavingNoticesAndLensWarningForObjectsOnly() {
        ObjectWindow w;
        QVERIFY(w.ready);
        w.lt->addLayerWithComponent(0);
        QVERIFY(waitForPhoto(*w.ctrl));

        // 选图层、开吸管、离开蒙版面板 -> 全部取消不改编辑
        const std::pair<const char*, std::function<void()>> ways[] = {
            {"select same layer", [&] { w.lt->setSelectedLayerIndex(0); }},
            {"leave masks panel", [&] {
                w.window->property("inspectorDock").value<QObject*>()->setProperty("activeGroup", QStringLiteral("light"));
                w.window->property("inspectorDock").value<QObject*>()->setProperty("activeGroup", QStringLiteral("masks"));
            }},
        };
        for (const auto& [name, action] : ways) {
            QVERIFY2(w.openTool(), name);
            w.clickSource(kBrightCenter);
            QTRY_VERIFY2(w.obj().state().selection().has_value(), name);
            action();
            QTRY_VERIFY2(!w.obj().isOpen(), name);
            QCOMPARE(w.layers().size(), size_t{1});
        }

        // 换照片时精修迟到：既不写进新照片也不写进旧照片
        QVERIFY(w.openTool());
        auto refineGate = w.core->hold("refine");
        w.clickSource(kBrightCenter);
        w.obj().finish();
        QTRY_VERIFY(!w.core->calls().empty() && w.core->calls().back() == "refine");
        w.ctrl->openFile(w.other);
        refineGate->release();
        QVERIFY(waitForPhoto(*w.ctrl));
        QVERIFY(!w.obj().isOpen() && w.layers().empty());

        // 切回 RAW，测试未修细提示、镜头变化重开、以及仅有物体蒙版时镜头过期提示说“物体”
        w.ctrl->openFile(QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/bayer-demosaic.dng"));
        QVERIFY(waitForPhoto(*w.ctrl));
        w.lt->clearAllLocalMasks();
        w.core->fineEdge = false;
        QVERIFY(w.openTool());
        w.clickSource(kBrightCenter);
        w.obj().finish();
        QTRY_VERIFY(!w.obj().isOpen());
        QCOMPARE(w.layers().size(), size_t{1});
        QCOMPARE(w.text("objectNoticeText"), QStringLiteral("这次的边缘没有修细，可以用画笔修整。"));
        // 改动镜头校正 -> SubjectMaskController 的镜头过期提示应使用“物体”而非“主体”
        w.ctrl->setLensDistortion(!w.ctrl->darkroomState().params.lensCorrection.distortion);
        QTRY_COMPARE(w.lt->subject()->noticeText(), QStringLiteral("照片设置已变化，请重新选择物体。"));
    }

    // 中德（及六语）面板状态文案可读性与截图采集
    void panelStatesReadableInLocales_data() {
        QTest::addColumn<QString>("locale");
        for (const char* loc : {"zh_CN", "de_DE", "en_US", "fr_FR", "ja_JP", "es_ES"}) {
            QTest::newRow(loc) << QString::fromLatin1(loc);
        }
    }
    void panelStatesReadableInLocales() {
        QFETCH(QString, locale);
        QLocale::setDefault(QLocale(locale));
        const QString lang = locale.left(2);
        const bool capture = !shots_.isEmpty() && (lang == QStringLiteral("zh") || lang == QStringLiteral("de"));

        ObjectWindow w;
        QVERIFY(w.ready);
        const auto checkRow = [&](const char* shotName) {
            QQuickItem* row = w.item("objectSelectRow");
            QVERIFY(row != nullptr);
            w.reveal(row);
            QList<QQuickItem*> texts;
            collectTextItems(row, texts);
            QVERIFY(!texts.isEmpty());
            for (const QQuickItem* ti : texts) {
                const QString s = ti->property("text").toString();
                QVERIFY2(lang == QStringLiteral("zh") || lang == QStringLiteral("ja") || !containsHan(s), qPrintable(s));
                QVERIFY2(!s.contains(QStringLiteral("{0}")) && !s.contains(QStringLiteral("{1}")), qPrintable(s));
                QVERIFY2(!ti->property("truncated").toBool(), qPrintable(s));
                const qreal left = ti->mapToItem(row, QPointF(0, 0)).x();
                QVERIFY2(left >= -1.0 && left + ti->width() <= row->width() + 1.0, qPrintable(s));
            }
            if (capture) {
                QTest::qWait(80);
                QDir().mkpath(shots_);
                QVERIFY(w.window->grabWindow().save(
                    QStringLiteral("%1/panel-%2-%3.png").arg(shots_, QString::fromLatin1(shotName), lang)));
            }
        };

        // 1. 初始按钮
        checkRow("idle");

        // 2. 缺模型
        auto missingCore = std::make_shared<BrightObjectCore>();
        missingCore->onCheckReady = [](const std::string&) {
            return rawlab::ObjectMaskReady{ObjectMaskFailure::ModelMissing, {}, false};
        };
        w.installCore(missingCore);
        QVERIFY(w.click("selectObjectButton"));
        QTRY_VERIFY(w.obj().needsModel());
        checkRow("model-missing");
        QVERIFY(w.click("objectCancelButton"));

        // 3. 缺显卡
        auto devCore = std::make_shared<BrightObjectCore>();
        devCore->onCheckReady = [](const std::string&) {
            return rawlab::ObjectMaskReady{ObjectMaskFailure::DeviceMissing, {}, false};
        };
        w.installCore(devCore);
        QVERIFY(w.click("selectObjectButton"));
        QTRY_VERIFY(w.obj().deviceMissing());
        checkRow("device-missing");
        QVERIFY(w.click("objectCancelButton"));

        // 4. 打开等待画框 -> 已有选区
        auto goodCore = std::make_shared<BrightObjectCore>();
        w.installCore(goodCore);
        QVERIFY(w.openTool());
        checkRow("draw");
        w.clickSource(kBrightCenter);
        QTRY_VERIFY(w.obj().state().selection().has_value());
        checkRow("correct");

        // 5. 未修细关闭后的残留提示
        goodCore->fineEdge = false;
        w.clickSource(kDarkPoint);
        w.obj().finish();
        QTRY_VERIFY(!w.obj().isOpen());
        checkRow("not-refined");
    }

    // C13：Undo/Redo 选中恢复出来的图层，外部热重载与 Agent 编辑新增图层不抢走当前选中。
    void undoRedoSelectsRestoredLayerWhileExternalAndAgentKeepSelection() {
        ObjectWindow w;
        QVERIFY(w.ready);
        w.lt->setShowMaskOverlay(true);

        auto makeBoxRaster = [](int x0, int x1, const QString& src) {
            std::vector<uint8_t> px(240 * 160, 0u);
            for (int y = 20; y < 140; ++y) {
                for (int x = x0; x < x1; ++x) px[static_cast<size_t>(y * 240 + x)] = 255u;
            }
            return object_test::encodeRaster(px, 240, 160, src);
        };

        // 层 0（左侧）与层 1（右侧物体）
        QVERIFY(w.lt->addSubjectLayer(makeBoxRaster(12, 60, QStringLiteral("fake/object/1;edge=birefnet-1024")),
                                      QStringLiteral("物体"), QStringLiteral("选择物体")));
        QVERIFY(w.lt->addSubjectLayer(makeBoxRaster(170, 228, QStringLiteral("fake/object/1;edge=birefnet-1024")),
                                      QStringLiteral("物体"), QStringLiteral("选择物体")));
        QVERIFY(waitForPhoto(*w.ctrl));
        QCOMPARE(w.layers().size(), size_t{2});
        QCOMPARE(w.lt->selectedLayerIndex(), 1);
        QTRY_VERIFY(!w.lt->maskOverlayImage().isNull());
        QVERIFY(findPixelArea(w.lt->maskOverlayImage(), [](QRgb p) { return qAlpha(p) > 70; }).left() > 0.6);

        // Undo 回到层 0
        w.ctrl->undo();
        QCOMPARE(w.layers().size(), size_t{1});
        QCOMPARE(w.lt->selectedLayerIndex(), 0);
        QTRY_VERIFY(!w.lt->maskOverlayImage().isNull() &&
                    findPixelArea(w.lt->maskOverlayImage(), [](QRgb p) { return qAlpha(p) > 70; }).right() < 0.4);

        // Redo 恢复层 1：必须自动选中恢复出来的层 1（不能停在旧的层 0）且叠加图切到右侧
        w.ctrl->redo();
        QCOMPARE(w.layers().size(), size_t{2});
        QCOMPARE(w.lt->selectedLayerIndex(), 1);
        QCOMPARE(w.lt->selectedComponentIndex(), 0);
        QTRY_VERIFY(!w.lt->maskOverlayImage().isNull() &&
                    findPixelArea(w.lt->maskOverlayImage(), [](QRgb p) { return qAlpha(p) > 70; }).left() > 0.6);

        // 切回选中层 0，然后模拟外部热重载新增层 2：不能抢走当前选中的层 0
        w.lt->setSelectedLayerIndex(0);
        QCOMPARE(w.lt->selectedLayerIndex(), 0);
        QVERIFY(w.ctrl->flushPendingSave());
        rawlab::EditStoreBridge extStore;
        extStore.setDataDir(w.ctrl->dataDir());
        rawlab::DarkroomState extState = w.ctrl->darkroomState();
        rawlab::LocalMaskLayerState extLayer;
        extLayer.id = "ext_layer_1";
        extLayer.name = "External";
        rawlab::MaskComponentState extComp;
        extComp.id = "ext_comp_1";
        extComp.kind = rawlab::MaskComponentKind::LinearGradient;
        extLayer.components.push_back(extComp);
        extState.params.localMasks.layers.push_back(extLayer);
        QVERIFY(extStore.savePhotoEdit(w.photo, extState, true));
        QTRY_COMPARE_WITH_TIMEOUT(w.layers().size(), size_t{3}, 5000);
        QCOMPARE(w.lt->selectedLayerIndex(), 0);
        QCOMPARE(w.lt->selectedComponentIndex(), 0);
    }

    // 智能体接管只推迟写入：工具和选区留着，按过的「完成」等接管结束再写。
    // 第一次接管要用户点「允许」；同一个智能体以后再改就不问了，两条路都要试。
    void agentTakeoverKeepsToolAndDelaysDone() {
        ObjectWindow w;
        QVERIFY(w.ready);
        QTemporaryDir ipc(QStringLiteral("/tmp/rl-obj-XXXXXX"));
        auto* agent = w.ctrl->agent();
        QVERIFY(agent->startIpcServer(ipc.path(), QStringLiteral("win-object")));
        QLocalSocket socket;
        const auto send = [&](const QString& method, QJsonObject params) {
            socket.abort();  // 每个请求一条连接
            socket.connectToServer(agent->endpointPath());
            QVERIFY(socket.waitForConnected(2000));
            params.insert(QStringLiteral("_auth"), QJsonObject{{QStringLiteral("token"), agent->bearerToken()}});
            params.insert(QStringLiteral("session_id"), QStringLiteral("object"));
            socket.write(QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), 1},
                                                   {QStringLiteral("method"), method}, {QStringLiteral("params"), params}})
                             .toJson(QJsonDocument::Compact) + '\n');
        };

        for (const bool asksUser : {true, false}) {
            const size_t layersBefore = w.layers().size();
            QVERIFY(w.openTool());
            const auto refineGate = w.core->hold("refine");
            w.clickSource(kBrightCenter);
            QTRY_VERIFY(w.obj().state().selection().has_value() && w.core->calls().back() == "refine");
            QTest::keyClick(w.window, Qt::Key_Return);
            QVERIFY(w.obj().state().isFinishing());

            const double exposure = asksUser ? 0.3 : 0.6;
            send(QStringLiteral("apply_edits"), {
                {QStringLiteral("mode"), QStringLiteral("diff")},
                {QStringLiteral("units"), QStringLiteral("ui")},
                {QStringLiteral("changes"), QJsonObject{{QStringLiteral("light.exposure"), 0.3}}},
                {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_cli")},
                                                           {QStringLiteral("source_note"), QStringLiteral("test")}}},
            });
            if (asksUser) {
                QTRY_VERIFY(agent->confirmationPending());
                agent->allowPendingTakeover();
            }
            QTRY_VERIFY2(std::abs(w.ctrl->exposureEv() - exposure) < 1e-4, socket.readAll().constData());
            QVERIFY(agent->takeoverLocked());

            refineGate->release();
            QTest::qWait(300);
            QVERIFY(w.obj().isOpen() && w.obj().state().isFinishing());
            QCOMPARE(w.layers().size(), layersBefore);

            send(QStringLiteral("release"), {});  // 由智能体自己交还；用户按停止的话下次又会询问
            QTRY_VERIFY(!agent->takeoverLocked());
            QTRY_COMPARE(w.layers().size(), layersBefore + 1u);
            QCOMPARE(QString::fromStdString(w.layers().back().name), QStringLiteral("物体"));
            QVERIFY(!w.obj().isOpen());
            // 智能体的调整和「物体」各占一步撤销
            w.ctrl->undo();
            QCOMPARE(w.layers().size(), layersBefore);
            QVERIFY(std::abs(w.ctrl->exposureEv() - exposure) < 1e-4);
            w.ctrl->redo();
            QCOMPARE(w.layers().size(), layersBefore + 1u);
            QVERIFY(waitForPhoto(*w.ctrl));
        }
    }

    // 按住「\」看原图时识别结果到了：松开后要看得到它，而不是没有颜色或停在旧的边缘。
    void areaArrivingWhileComparingShowsAfterwards() {
        ObjectWindow w;
        QVERIFY(w.ready);
        w.ctrl->setPreviewLongEdge(2048);
        for (const char* late : {"select", "refine"}) {
            QVERIFY(w.openTool());
            const auto gate = w.core->hold(late);
            w.clickSource(kBrightCenter);
            QTRY_VERIFY2(w.core->calls().back() == late, late);
            const bool coarseShown = std::string(late) == "refine";
            if (coarseShown) QTRY_VERIFY(!w.obj().overlayImage().isNull());
            const quint64 before = w.obj().overlayRevision();

            QTest::keyPress(w.window, Qt::Key_Backslash);
            QVERIFY(w.ctrl->comparingBefore());
            gate->release();
            QTRY_VERIFY2(w.obj().state().selection() && w.obj().state().selection()->hasFineEdge, late);
            QTest::qWait(400);
            QTest::keyRelease(w.window, Qt::Key_Backslash);
            QVERIFY(!w.ctrl->comparingBefore());
            QTRY_VERIFY2(!w.obj().overlayImage().isNull() && w.obj().overlayRevision() > before, late);
            w.obj().cancel();
        }
    }

    // X3F 的 Normal 模式只有解码整张照片才知道尺寸，要好几秒；画选区只要长宽比，不能等这个。
    void areaOfNormalX3fDoesNotNeedAFullDecode() {
        ObjectWindow w;
        QVERIFY(w.ready);
        const QString photo = w.tmp.filePath(QStringLiteral("a.x3f"));
        QVERIFY(QFile::copy(QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/bayer-demosaic.dng"), photo));
        w.ctrl->openFile(photo);
        QVERIFY(waitForPhoto(*w.ctrl));
        w.ctrl->setX3fMode(static_cast<int>(SONY2FUJI_X3F_NORMAL));
        const std::vector<uint8_t> px(64 * 48, 255u);
        const auto job = w.lt->buildObjectMaskOverlayJob(object_test::encodeRaster(px, 64, 48), true, 1u);
        QVERIFY(job);
        const QJsonObject edit = QJsonDocument::fromJson(QByteArray::fromStdString(job->editStateJson)).object();
        QCOMPARE(edit.value(QStringLiteral("x3f_mode")).toString(), QStringLiteral("legacy"));
        QCOMPARE(w.ctrl->x3fMode(), static_cast<int>(SONY2FUJI_X3F_NORMAL));
    }

    // Normal 模式不允许镜头校正：叠加任务借用 Legacy 时必须把镜头校正一并关掉，且不改照片自身设置；
    // Legacy 模式本身允许镜头校正，叠加任务仍保留镜头校正。
    void normalX3fOverlayDisablesLensCorrectionWhileLegacyKeepsIt() {
        ObjectWindow w;
        QVERIFY(w.ready);
        const QString photo = w.tmp.filePath(QStringLiteral("lens.x3f"));
        QVERIFY(QFile::copy(QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/bayer-demosaic.dng"), photo));
        w.ctrl->openFile(photo);
        QVERIFY(waitForPhoto(*w.ctrl));

        w.ctrl->setLensDistortion(true);
        QVERIFY(w.ctrl->lensCorrectionState().value(QStringLiteral("distortion")).toBool());

        const std::vector<uint8_t> px(64 * 48, 255u);
        const auto raster = object_test::encodeRaster(px, 64, 48);

        // Legacy 模式保留镜头校正
        w.ctrl->setX3fMode(static_cast<int>(SONY2FUJI_X3F_LEGACY));
        const auto legacyJob = w.lt->buildObjectMaskOverlayJob(raster, true, 1u);
        QVERIFY(legacyJob);
        const QJsonObject legacyRoot = QJsonDocument::fromJson(QByteArray::fromStdString(legacyJob->editStateJson)).object();
        QCOMPARE(legacyRoot.value(QStringLiteral("x3f_mode")).toString(), QStringLiteral("legacy"));
        const QJsonObject legacyLens = legacyRoot.value(QStringLiteral("edits")).toObject().value(QStringLiteral("lens_correction")).toObject();
        QVERIFY(legacyLens.value(QStringLiteral("distortion")).toBool());

        // Normal 模式切到叠加任务：x3f_mode 借用 legacy，但必须关掉镜头校正，同时照片自身保持 Normal + distortion=true
        w.ctrl->setX3fMode(static_cast<int>(SONY2FUJI_X3F_NORMAL));
        const auto normalJob = w.lt->buildObjectMaskOverlayJob(raster, true, 2u);
        QVERIFY(normalJob);
        const QJsonObject normalRoot = QJsonDocument::fromJson(QByteArray::fromStdString(normalJob->editStateJson)).object();
        QCOMPARE(normalRoot.value(QStringLiteral("x3f_mode")).toString(), QStringLiteral("legacy"));
        QVERIFY(!normalRoot.value(QStringLiteral("edits")).toObject().contains(QStringLiteral("lens_correction")));
        QCOMPARE(w.ctrl->x3fMode(), static_cast<int>(SONY2FUJI_X3F_NORMAL));
        QVERIFY(w.ctrl->lensCorrectionState().value(QStringLiteral("distortion")).toBool());
    }

private:
    QString shots_;
    QTemporaryDir cache_;
};

QTEST_MAIN(ObjectMaskUiTests)
#include "object_mask_ui_tests.moc"
