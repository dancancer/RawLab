#include "object_ui_harness.h"

#include "Bridge/SubjectMask/SubjectMaskController.h"

#include <QAccessible>
#include <QCursor>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QLocale>
#include <QQmlComponent>
#include <QQmlContext>

#include <cmath>

using object_test::BrightObjectCore;
using object_test::kBrightBox;
using object_test::kBrightCenter;
using object_test::kDarkPoint;
using object_test::ObjectWindow;
using object_test::waitForPhoto;

namespace {

constexpr QPoint kStep(-90, 60);

// QTest 一次只记得一个键，这里自己说明哪些键正按着，走的还是同一条系统事件通道。
struct Mouse {
    QQuickWindow* window;
    Qt::MouseButtons held = Qt::NoButton;

    void send(QEvent::Type type, const QPoint& at, Qt::MouseButton button) const {
        QTest::lastMouseTimestamp += 600;  // 隔开，免得当成双击
        qt_handleMouseEvent(window, at, window->mapToGlobal(at), held, button, type, Qt::NoModifier, QTest::lastMouseTimestamp);
        QCoreApplication::processEvents();
    }
    void press(Qt::MouseButton button, const QPoint& at) {
        held |= button;
        send(QEvent::MouseButtonPress, at, button);
    }
    void release(Qt::MouseButton button, const QPoint& at) {
        held &= ~Qt::MouseButtons(button);
        send(QEvent::MouseButtonRelease, at, button);
    }
    void move(const QPoint& at) const { send(QEvent::MouseMove, at, Qt::NoButton); }
    void glide(const QPoint& from, const QPoint& to) const {
        for (int i = 1; i <= 5; ++i) move(from + (to - from) * i / 5);
    }
    void drag(Qt::MouseButton button, const QPoint& from, const QPoint& to) {
        press(button, from);
        glide(from, to);
        release(button, to);
    }
};

struct PanWindow : ObjectWindow {
    using ObjectWindow::ObjectWindow;

    Mouse mouse{window};

    QRectF bounds() const { return objectOverlay->imageBounds(); }

    // 放大到比画布大得多，亮块留在画布里。
    void zoomIn() {
        ctrl->setActualSize();
        ctrl->setZoomScale(8.0);
        ctrl->panBy(400.0, 200.0);
        (void)window->grabWindow();
    }

    QPointF moved(const QRectF& before) const { return bounds().topLeft() - before.topLeft(); }

    QPoint canvasPoint(double x, double y) const {
        return objectOverlay->mapToScene({objectOverlay->width() * x, objectOverlay->height() * y}).toPoint();
    }

    void spaceDrag(const QPoint& from, const QPoint& delta) {
        mouse.move(from);
        QTest::keyPress(window, Qt::Key_Space);
        mouse.drag(Qt::LeftButton, from, from + delta);
        QTest::keyRelease(window, Qt::Key_Space);
    }

    const std::vector<rawlab::ObjectPrompt::Point>& points() const {
        shown_ = obj().state().prompt();
        return shown_.points;
    }

    // 键盘焦点停在上面的控件。面板里现有的按钮都不收焦点，将来的可能会；输入框是预设改名用的那种。
    QQuickItem* addFocused(const char* type) {
        QQmlComponent component(&engine);
        component.setData(QByteArray("import QtQuick\nimport QtQuick.Controls\n") + type, {});
        auto* added = qobject_cast<QQuickItem*>(component.create());
        if (!added) return nullptr;
        added->setParent(window);
        added->setParentItem(item("localMasksPanel"));
        added->forceActiveFocus();
        return added;
    }

private:
    mutable rawlab::ObjectPrompt shown_;
};

bool near(const QPointF& a, const QPointF& b, double tolerance = 0.6) {
    return std::abs(a.x() - b.x()) <= tolerance && std::abs(a.y() - b.y()) <= tolerance;
}

QString text(const QPointF& p) { return QStringLiteral("(%1, %2)").arg(p.x()).arg(p.y()); }

QRectF sceneRect(const QQuickItem* item) { return item->mapRectToScene(QRectF(0, 0, item->width(), item->height())); }

}  // namespace

#define VERIFY_MOVED(w, before, step) \
    QVERIFY2(near((w).moved(before), QPointF(step)), qPrintable(text((w).moved(before))))

class ObjectPanUiTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        shots_ = qEnvironmentVariable("RAWLAB_OBJECT_SCREENSHOT_DIR");
        QVERIFY(cache_.isValid());
        qputenv("XDG_CACHE_HOME", cache_.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", cache_.path().toUtf8());
    }
    void init() { QLocale::setDefault(QLocale(QStringLiteral("zh_CN"))); }

    // 按住空格拖动：刚打开工具、点过面板里的按钮和开关、点过照片之后都要能用。
    void spaceDragMovesThePhotoWhileTheToolIsOpen_data() {
        QTest::addColumn<QString>("situation");
        for (const char* name : {"opened", "overlaySwitch", "layerSwitch", "stepBack", "photoClick"}) QTest::newRow(name) << name;
    }
    void spaceDragMovesThePhotoWhileTheToolIsOpen() {
        QFETCH(QString, situation);
        PanWindow w;
        QVERIFY(w.ready);
        if (situation == QLatin1String("layerSwitch")) QVERIFY(w.lt->addLayerWithComponent(0) >= 0);
        w.zoomIn();
        QVERIFY(w.openTool());
        if (situation == QLatin1String("overlaySwitch")) QVERIFY(w.click("toggleMaskOverlayButton"));
        if (situation == QLatin1String("layerSwitch")) QVERIFY(w.click("maskLayerEnable_0"));
        if (situation == QLatin1String("stepBack") || situation == QLatin1String("photoClick")) w.clickSource(kBrightCenter);
        if (situation == QLatin1String("stepBack")) QVERIFY(w.click("objectStepBackButton"));
        QVERIFY(w.obj().isOpen());

        const rawlab::ObjectPrompt prompt = w.obj().state().prompt();
        const QRectF before = w.bounds();
        w.spaceDrag(w.canvasPoint(0.6, 0.6), kStep);
        VERIFY_MOVED(w, before, kStep);
        QVERIFY(w.obj().state().prompt() == prompt);
        QVERIFY(!w.objectOverlay->spacePanActive());
    }

    // 打开工具前正在输入框里打字：打开后空格要移动照片，不能还往输入框里打。
    void openingTheToolTakesTheFocusOutOfATextField() {
        PanWindow w;
        QVERIFY(w.ready);
        w.zoomIn();
        QQuickItem* field = w.addFocused("TextField { width: 60 }");
        QVERIFY(field);
        QVERIFY(field->hasActiveFocus());
        QVERIFY(w.openTool());
        const QRectF before = w.bounds();
        w.spaceDrag(w.canvasPoint(0.6, 0.6), kStep);
        VERIFY_MOVED(w, before, kStep);
        QCOMPARE(field->property("text").toString(), QString());
    }

    // 焦点在按钮上：指针在放大的照片上时空格移动照片，别处仍然按下按钮；输入框照常收空格。
    void spaceStillPressesAFocusedButtonAwayFromThePhoto() {
        PanWindow w;
        QVERIFY(w.ready);
        w.zoomIn();
        QVERIFY(w.openTool());
        QQuickItem* button = w.addFocused("Button { property int presses: 0; focusPolicy: Qt.StrongFocus; "
                                          "width: 60; height: 24; onClicked: ++presses }");
        QVERIFY(button && button->hasActiveFocus());

        const QRectF before = w.bounds();
        w.spaceDrag(w.canvasPoint(0.6, 0.6), kStep);
        VERIFY_MOVED(w, before, kStep);
        QCOMPARE(button->property("presses").toInt(), 0);
        QVERIFY(w.obj().state().prompt().isEmpty());

        // 松开后焦点回到按钮；指针离开照片，空格按它。
        QVERIFY(button->hasActiveFocus());
        w.mouse.move(ObjectWindow::center(w.item("objectCancelButton")));
        QTest::keyClick(w.window, Qt::Key_Space);
        QCOMPARE(button->property("presses").toInt(), 1);

        // 没放大时照片不用移动，空格也按它。
        w.ctrl->toggleFitActual();
        QVERIFY(w.ctrl->fitMode());
        w.mouse.move(w.canvasPoint(0.5, 0.5));
        QTest::keyClick(w.window, Qt::Key_Space);
        QCOMPARE(button->property("presses").toInt(), 2);

        // 光标在输入框里：指针在放大的照片上，空格也还是打字，照片不动。
        w.zoomIn();
        QQuickItem* field = w.addFocused("TextField { width: 60 }");
        QVERIFY(field && field->hasActiveFocus());
        const QRectF still = w.bounds();
        w.mouse.move(w.canvasPoint(0.6, 0.6));
        QTest::keyPress(w.window, Qt::Key_Space);
        QVERIFY(field->hasActiveFocus() && !w.objectOverlay->spacePanActive());
        QTest::keyRelease(w.window, Qt::Key_Space);
        QCOMPARE(field->property("text").toString(), QStringLiteral(" "));
        QCOMPARE(w.bounds(), still);
    }

    // 移动以后，下一次点击和下一个框落在对的地方，已有的点和框跟着照片走。
    void clicksAndBoxesLandRightAfterMoving_data() {
        QTest::addColumn<bool>("middle");
        QTest::newRow("space") << false;
        QTest::newRow("middle") << true;
    }
    void clicksAndBoxesLandRightAfterMoving() {
        QFETCH(bool, middle);
        PanWindow w;
        QVERIFY(w.ready);
        w.zoomIn();
        QVERIFY(w.openTool());
        w.dragSource(kBrightBox);
        QVERIFY(w.obj().state().prompt().box.has_value());
        const QRectF box = *w.obj().state().prompt().box;
        QTRY_VERIFY(!w.obj().state().isFinding());

        const QPoint boxCorner = w.sourceScenePoint(box.topLeft());
        const QPoint from = w.canvasPoint(0.5, 0.5);
        const auto pan = [&](const QPoint& delta) {
            const QRectF before = w.bounds();
            if (middle) w.mouse.drag(Qt::MiddleButton, from, from + delta);
            else w.spaceDrag(from, delta);
            return near(w.moved(before), QPointF(delta));
        };
        QVERIFY(pan(kStep));
        QVERIFY(w.obj().state().prompt().box == box);
        QVERIFY(near(w.sourceScenePoint(box.topLeft()) - boxCorner, kStep, 1.0));

        const QPointF spot(0.42, 0.45);
        w.clickSource(spot);
        QCOMPARE(w.points().size(), size_t{1});
        QVERIFY(near(QPointF(w.points()[0].x, w.points()[0].y), spot, 0.002));
        // 再移动一次，点在新位置上仍然点得中，点中就去掉它。
        QVERIFY(pan({70, -40}));
        w.clickSource(spot);
        QVERIFY(w.points().empty());

        const QRectF next(0.3, 0.3, 0.12, 0.15);
        w.dragSource(next);
        QVERIFY(w.obj().state().prompt().box.has_value());
        QVERIFY(near(w.obj().state().prompt().box->topLeft(), next.topLeft(), 0.002));
        QVERIFY(near(w.obj().state().prompt().box->bottomRight(), next.bottomRight(), 0.002));
    }

    // 鼠标中键：每种画布状态下都能移动照片，指针是握住的手，不画、不点、不选、不删。
    void middleDragMovesThePhotoInEveryCanvasMode_data() {
        QTest::addColumn<QString>("mode");
        for (const char* name : {"object", "brush", "linear", "radial", "luminance", "heal", "plain", "split", "preview"}) QTest::newRow(name) << name;
    }
    void middleDragMovesThePhotoInEveryCanvasMode() {
        QFETCH(QString, mode);
        PanWindow w;
        QVERIFY(w.ready);
        if (mode == QLatin1String("brush")) QVERIFY(w.lt->addLayerWithComponent(2) >= 0);
        if (mode == QLatin1String("linear")) QVERIFY(w.lt->addLayerWithComponent(0) >= 0);
        if (mode == QLatin1String("radial")) QVERIFY(w.lt->addLayerWithComponent(1) >= 0);
        if (mode == QLatin1String("luminance")) {
            QVERIFY(w.lt->addLayerWithComponent(3) >= 0);
            w.lt->setRangeEyedropperActive(true);
        }
        if (mode == QLatin1String("heal")) {
            w.lt->setActiveTool(rawlab::LocalToolsController::ToolSpotHeal);
            QVERIFY(w.lt->addSpotCircle(0.5, 0.5) >= 0);
        }
        if (mode == QLatin1String("plain") || mode == QLatin1String("split")) w.lt->deactivateTools();
        if (mode == QLatin1String("split")) w.ctrl->loupe()->toggleSplitCompare();
        if (mode == QLatin1String("preview")) {
            QVERIFY(QMetaObject::invokeMethod(w.window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("preview"))));
        }
        QVERIFY(waitForPhoto(*w.ctrl));
        w.zoomIn();
        if (mode == QLatin1String("object")) {
            QVERIFY(w.openTool());
            w.clickSource(kBrightCenter);
            QTRY_VERIFY(w.obj().state().selection().has_value());
        }

        const auto masks = w.lt->maskStack();
        const auto spots = w.lt->spotStack();
        const int selectedSpot = w.lt->selectedSpotIndex();
        const int steps = w.ctrl->undoCount();
        const rawlab::ObjectPrompt prompt = w.obj().state().prompt();
        QQuickItem* const focus = w.window->activeFocusItem();

        // 从控制点、已有的点和修复圈上开始拖，也只移动照片。
        const QPoint from = mode == QLatin1String("object") ? w.sourceScenePoint(kBrightCenter) : w.sourceScenePoint({0.5, 0.5});
        const QRectF before = w.bounds();
        w.mouse.move(from);
        const Qt::CursorShape idle = w.window->cursor().shape();
        w.mouse.press(Qt::MiddleButton, from);
        QCOMPARE(w.window->cursor().shape(), Qt::ClosedHandCursor);
        w.mouse.glide(from, from + kStep);
        QCOMPARE(w.window->cursor().shape(), Qt::ClosedHandCursor);
        w.mouse.release(Qt::MiddleButton, from + kStep);
        VERIFY_MOVED(w, before, kStep);
        w.mouse.move(from + kStep);
        w.mouse.move(from);
        QVERIFY(w.window->cursor().shape() != Qt::ClosedHandCursor || idle == Qt::ClosedHandCursor);

        // 只按一下、没有移动：什么都不发生。
        const QRectF rest = w.bounds();
        w.mouse.press(Qt::MiddleButton, from);
        w.mouse.release(Qt::MiddleButton, from);
        QTest::mouseDClick(w.window, Qt::MiddleButton, {}, from);
        QCOMPARE(w.bounds(), rest);

        QVERIFY(w.lt->maskStack() == masks);
        QVERIFY(w.lt->spotStack() == spots);
        QCOMPARE(w.lt->selectedSpotIndex(), selectedSpot);
        QCOMPARE(w.ctrl->undoCount(), steps);
        QVERIFY(w.obj().state().prompt() == prompt);
        QCOMPARE(w.window->activeFocusItem(), focus);
        if (mode == QLatin1String("luminance")) QVERIFY(w.lt->rangeEyedropperActive());

        // 没放大时照片就在窗口里，中键拖动不改变它。
        w.ctrl->toggleFitActual();
        (void)w.window->grabWindow();
        const QRectF fit = w.bounds();
        w.mouse.drag(Qt::MiddleButton, from, from + kStep);
        QCOMPARE(w.bounds(), fit);
        QVERIFY(w.ctrl->fitMode());
    }

    // 左键拖着时中键不起作用，左键那一笔照样完成；中键拖着时左键不起作用。
    void theFirstButtonOwnsTheDrag() {
        PanWindow w;
        QVERIFY(w.ready);
        w.zoomIn();
        QVERIFY(w.openTool());

        const QPoint a = w.sourceScenePoint(kBrightBox.topLeft());
        const QPoint b = w.sourceScenePoint(kBrightBox.bottomRight());
        const QPoint half = (a + b) / 2;
        const QRectF before = w.bounds();
        w.mouse.press(Qt::LeftButton, a);
        w.mouse.glide(a, half);
        QVERIFY(w.objectOverlay->dragging());
        w.mouse.press(Qt::MiddleButton, half);
        w.mouse.glide(half, half + QPoint(20, 20));
        w.mouse.release(Qt::MiddleButton, half + QPoint(20, 20));
        QCOMPARE(w.bounds(), before);
        QVERIFY(w.objectOverlay->dragging());
        w.mouse.glide(half + QPoint(20, 20), b);
        w.mouse.release(Qt::LeftButton, b);
        QVERIFY(w.obj().state().prompt().box.has_value());
        QVERIFY(near(w.obj().state().prompt().box->topLeft(), kBrightBox.topLeft(), 0.003));
        QVERIFY(near(w.obj().state().prompt().box->bottomRight(), kBrightBox.bottomRight(), 0.003));

        const rawlab::ObjectPrompt prompt = w.obj().state().prompt();
        const QPoint from = w.canvasPoint(0.5, 0.5);
        w.mouse.press(Qt::MiddleButton, from);
        w.mouse.glide(from, from + kStep / 2);
        w.mouse.press(Qt::LeftButton, from + kStep / 2);
        w.mouse.glide(from + kStep / 2, from + kStep);
        w.mouse.release(Qt::LeftButton, from + kStep);
        VERIFY_MOVED(w, before, kStep);
        w.mouse.glide(from + kStep, from + kStep * 2);
        VERIFY_MOVED(w, before, kStep * 2);
        // 先松中键：移动到此为止，左键还按着也不接着画。
        w.mouse.press(Qt::LeftButton, from + kStep * 2);
        w.mouse.release(Qt::MiddleButton, from + kStep * 2);
        w.mouse.glide(from + kStep * 2, from);
        w.mouse.release(Qt::LeftButton, from);
        VERIFY_MOVED(w, before, kStep * 2);
        QVERIFY(w.obj().state().prompt() == prompt);
        QVERIFY(!w.objectOverlay->dragging());

        // 用左键拖动没有工具的画布时也一样。
        w.obj().cancel();
        w.lt->deactivateTools();
        const QRectF plain = w.bounds();
        w.mouse.press(Qt::LeftButton, from);
        w.mouse.glide(from, from + kStep / 2);
        w.mouse.press(Qt::MiddleButton, from + kStep / 2);
        w.mouse.glide(from + kStep / 2, from + kStep);
        w.mouse.release(Qt::MiddleButton, from + kStep);
        w.mouse.glide(from + kStep, from + kStep * 2);
        w.mouse.release(Qt::LeftButton, from + kStep * 2);
        VERIFY_MOVED(w, plain, kStep * 2);
    }

    // 画笔画到一半按中键：这一笔不断，照片不动。
    void middlePressDuringABrushStrokeChangesNothing() {
        PanWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.lt->addLayerWithComponent(2) >= 0);
        QVERIFY(waitForPhoto(*w.ctrl));
        w.zoomIn();
        const QRectF before = w.bounds();
        const int steps = w.ctrl->undoCount();
        const QPoint from = w.canvasPoint(0.4, 0.4);
        w.mouse.press(Qt::LeftButton, from);
        w.mouse.glide(from, from + QPoint(60, 0));
        w.mouse.press(Qt::MiddleButton, from + QPoint(60, 0));
        w.mouse.glide(from + QPoint(60, 0), from + QPoint(120, 0));
        w.mouse.release(Qt::MiddleButton, from + QPoint(120, 0));
        w.mouse.glide(from + QPoint(120, 0), from + QPoint(180, 0));
        w.mouse.release(Qt::LeftButton, from + QPoint(180, 0));
        QCOMPARE(w.bounds(), before);
        const auto& strokes = w.lt->maskStack().layers.back().components.back().brush.strokes;
        QCOMPARE(strokes.size(), size_t{1});
        QCOMPARE(w.ctrl->undoCount(), steps + 1);
    }

    // 滚轮仍然缩放；按着滚轮拖动时难免带动它，这时不缩放。
    void wheelZoomsExceptWhileItIsHeldDown() {
        PanWindow w;
        QVERIFY(w.ready);
        w.zoomIn();
        QVERIFY(w.openTool());
        const QPoint at = w.canvasPoint(0.5, 0.5);
        w.mouse.move(at);
        const double scale = w.ctrl->zoomScale();
        w.mouse.press(Qt::MiddleButton, at);
        QTest::wheelEvent(w.window, at, {0, 120});
        QCOMPARE(w.ctrl->zoomScale(), scale);
        w.mouse.release(Qt::MiddleButton, at);
        QTest::wheelEvent(w.window, at, {0, 120});
        QVERIFY(w.ctrl->zoomScale() > scale);
    }

    // 提示：每次打开工具都有，关掉后这一次不再出现，跟着工具一起消失。
    void tipComesWithTheToolAndStaysClosedUntilTheNextTime() {
        PanWindow w;
        QVERIFY(w.ready);
        QVERIFY(!w.visible("objectPanTip"));
        QQuickItem* const focus = w.window->activeFocusItem();
        QVERIFY(w.click("selectObjectButton"));
        QVERIFY(w.visible("objectPanTip"));  // 没放大、模型还在准备时也马上出现
        QCOMPARE(w.window->activeFocusItem(), focus);
        QCOMPARE(w.text("objectPanTipText"), QStringLiteral("放大后想移动照片：按住空格键或鼠标中键拖动。"));
        QTRY_VERIFY(w.obj().state().hint(false) == rawlab::ObjectSelectState::Hint::simple(rawlab::ObjectSelectState::HintKind::Draw));
        (void)w.window->grabWindow();
        const QRectF canvas = sceneRect(w.item("editorCanvasArea"));
        const QRectF tip = sceneRect(w.item("objectPanTip"));
        QVERIFY(canvas.contains(tip));
        QVERIFY(tip.top() - canvas.top() < 20.0);
        QVERIFY(std::abs(tip.center().x() - canvas.center().x()) < 1.0);

        // 点在卡片上不算点照片，点在旁边照常。
        w.zoomIn();
        const QRectF photo = w.objectOverlay->mapRectToScene(w.bounds());
        QVERIFY(photo.contains(tip.adjusted(-30, 0, 0, 30)));
        QTest::mouseClick(w.window, Qt::LeftButton, {}, ObjectWindow::center(w.item("objectPanTipText")));
        QVERIFY(w.points().empty());
        (void)w.core->hold("select");  // 这里没有亮块：结果先到的话会从头再来，第二个点就成了第一个
        QTest::mouseClick(w.window, Qt::LeftButton, {}, (tip.bottomLeft() + QPointF(20, 6)).toPoint());
        QCOMPARE(w.points().size(), size_t{1});
        QTest::mouseClick(w.window, Qt::LeftButton, {}, (tip.topLeft() + QPointF(-12, 10)).toPoint());
        QCOMPARE(w.points().size(), size_t{2});
        QVERIFY(w.visible("objectPanTip"));

        // 关掉以后，这一次怎么操作都不再出现，包括照片设置变了要重新选。
        QVERIFY(w.click("objectPanTipCloseButton"));
        QVERIFY(!w.visible("objectPanTip") && w.obj().isOpen());
        QCOMPARE(w.points().size(), size_t{2});
        // 照片此时仍处于 8× 放大与平移状态，点击必须落在画布可视区域内（避免落到右侧调整栏上误点按钮）。
        const QPoint insideCanvas = w.canvasPoint(0.5, 0.5);
        QVERIFY(canvas.contains(insideCanvas));
        QTest::mouseClick(w.window, Qt::LeftButton, {}, insideCanvas);
        QCOMPARE(w.points().size(), size_t{3});
        w.ctrl->setLensDistortion(true);
        QVERIFY(waitForPhoto(*w.ctrl));
        QVERIFY(w.obj().isOpen() && !w.visible("objectPanTip"));

        // 下次打开又有；取消、Escape、换工具、换照片时跟着消失。
        for (const char* way : {"cancel", "escape", "tool", "done", "photo"}) {
            if (w.obj().isOpen()) w.obj().cancel();
            QVERIFY2(!w.visible("objectPanTip"), way);
            QVERIFY2(w.openTool() && w.visible("objectPanTip"), way);
            const QByteArray name(way);
            if (name == "cancel") QVERIFY(w.click("objectCancelButton"));
            if (name == "escape") QTest::keyClick(w.window, Qt::Key_Escape);
            if (name == "tool") w.window->property("inspectorDock").value<QObject*>()->setProperty("activeGroup", QStringLiteral("heal"));
            if (name == "done") {
                w.clickSource(kBrightCenter);
                QTRY_VERIFY(w.obj().state().selection().has_value());
                QVERIFY(w.click("objectDoneButton"));
            }
            if (name == "photo") w.ctrl->openFile(w.other);
            QTRY_VERIFY2(!w.obj().isOpen(), way);
            QVERIFY2(!w.visible("objectPanTip"), way);
            if (name == "tool") w.window->property("inspectorDock").value<QObject*>()->setProperty("activeGroup", QStringLiteral("masks"));
            QVERIFY(waitForPhoto(*w.ctrl));
        }
        QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
    }

    // 「不再提醒」记在这台设备上，重启后还算数，不写进照片的编辑记录。
    void neverShowAgainOutlivesARestartAndStaysOutOfTheEdits() {
        QTemporaryDir data;
        const QString marker = QStringLiteral("pan_tip");
        {
            PanWindow w(data.path());
            QVERIFY(w.ready);
            QVERIFY(w.openTool());
            QVERIFY(w.click("objectPanTipNeverButton"));
            QVERIFY(!w.visible("objectPanTip") && w.obj().isOpen());
            QVERIFY(w.click("objectCancelButton"));
            QVERIFY(w.openTool());
            QVERIFY(!w.visible("objectPanTip"));
            w.clickSource(kBrightCenter);
            QTRY_VERIFY(w.obj().state().selection().has_value());
            QVERIFY(w.click("objectDoneButton"));
            QTRY_VERIFY(!w.obj().isOpen());
            QVERIFY(waitForPhoto(*w.ctrl));
        }
        QStringList holders;
        for (QDirIterator it(data.path(), QDir::Files, QDirIterator::Subdirectories); it.hasNext();) {
            QFile file(it.next());
            QVERIFY(file.open(QIODevice::ReadOnly));
            if (file.readAll().contains(marker.toUtf8())) holders << QFileInfo(file).fileName();
        }
        QCOMPARE(holders, QStringList{QStringLiteral("object-select.json")});

        PanWindow again(data.path());
        QVERIFY(again.ready);
        QVERIFY(again.openTool());
        QVERIFY(!again.visible("objectPanTip"));
    }

    // 工具用不了时不显示；模型装好后同一次打开里就出现。
    void tipWaitsUntilTheToolCanBeUsed() {
        PanWindow w;
        QVERIFY(w.ready);
        for (const auto failure : {rawlab::ObjectMaskFailure::ModelMissing, rawlab::ObjectMaskFailure::Unsupported,
                                   rawlab::ObjectMaskFailure::DeviceMissing}) {
            auto core = std::make_shared<BrightObjectCore>();
            core->failureOverride = [failure](const std::string&) { return std::optional(failure); };
            w.installCore(core);
            QVERIFY(w.click("selectObjectButton"));
            QTRY_VERIFY(!w.obj().isOpen() || w.obj().needsModel() || w.obj().deviceMissing());
            QVERIFY(!w.visible("objectPanTip"));
            w.obj().leave();
        }
        w.installCore(std::make_shared<BrightObjectCore>());
        QVERIFY(w.openTool());
        QVERIFY(w.visible("objectPanTip"));
    }

    // 顶上的软打样、照片信息和提示卡互不遮挡；窗口最窄、每种语言都放得下；读屏能读出名字。
    void tipStaysClearOfOtherNoticesInEveryLanguage() {
        QAccessible::setActive(true);
        for (const char* language : {"zh_CN", "en_US", "de_DE", "fr_FR", "ja_JP", "es_ES"}) {
            QLocale::setDefault(QLocale(QString::fromLatin1(language)));
            PanWindow w;
            QVERIFY(w.ready);
            for (const int width : {1440, 1000}) {
                w.window->resize(width, 920);
                QVERIFY(w.openTool());
                for (const bool proof : {false, true}) for (const bool info : {false, true}) {
                    w.ctrl->loupe()->setSoftProofEnabled(proof);
                    w.window->setProperty("infoVisible", info);
                    QTest::qWait(30);
                    const QImage shot = w.window->grabWindow();
                    const QByteArray where = QByteArray(language) + ' ' + QByteArray::number(width) + (proof ? " proof" : "") + (info ? " info" : "");
                    if (!shots_.isEmpty()) shot.save(QDir(shots_).filePath(QStringLiteral("pan-tip-%1.png").arg(QString::fromLatin1(where).replace(' ', '-'))));
                    const QRectF tip = sceneRect(w.item("objectPanTip"));
                    QVERIFY2(sceneRect(w.item("editorCanvasArea")).contains(tip), where);
                    for (const char* other : {"softProofBanner", "photoInfoOverlay"}) {
                        if (w.visible(other)) QVERIFY2(!sceneRect(w.item(other)).intersects(tip), where + ' ' + other);
                    }
                    QCOMPARE(w.visible("softProofBanner"), proof);
                    QCOMPARE(w.visible("photoInfoOverlay"), info);
                    QQuickItem* text = w.item("objectPanTipText");
                    QVERIFY2(text->property("contentWidth").toReal() <= text->width() + 0.5, where);
                    QVERIFY2(text->property("contentHeight").toReal() <= text->height() + 0.5, where);
                    QVERIFY2(tip.contains(sceneRect(text)), where);
                    QQuickItem* never = w.item("objectPanTipNeverButton");
                    QVERIFY2(never->width() >= never->implicitWidth() - 0.5, where);
                    QVERIFY2(!sceneRect(never).intersects(sceneRect(w.item("objectPanTipCloseButton"))), where);
                }
                w.ctrl->loupe()->setSoftProofEnabled(false);
                w.window->setProperty("infoVisible", false);

                for (const auto& [name, key] : {std::pair{"objectPanTipText", "放大后想移动照片：按住空格键或鼠标中键拖动。"},
                                                std::pair{"objectPanTipNeverButton", "不再提醒"}, std::pair{"objectPanTipCloseButton", "关闭提示"}}) {
                    QAccessibleInterface* face = QAccessible::queryAccessibleInterface(w.item(name));
                    QVERIFY2(face && face->isValid(), name);
                    QCOMPARE(face->text(QAccessible::Name), w.ctrl->trKey(QString::fromUtf8(key)));
                    if (qstrcmp(name, "objectPanTipText") != 0) QCOMPARE(face->role(), QAccessible::Button);
                }
                w.obj().cancel();
            }
            QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
        }
    }

private:
    QString shots_;
    QTemporaryDir cache_;
};

QTEST_MAIN(ObjectPanUiTests)
#include "object_pan_ui_tests.moc"
