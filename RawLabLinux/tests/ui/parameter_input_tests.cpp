#include "Bridge/DevelopController.h"
#include "Bridge/LocalTools/LocalToolsController.h"
#include "Bridge/Store/SharedEditStore.h"
#include "Bridge/Ui/ParameterInputGuard.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <cmath>
#include <functional>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

using namespace rawlab;

namespace {

QQuickItem* findQuickItem(QQuickItem* root, const QString& objectName) {
    if (!root) return nullptr;
    if (root->objectName() == objectName) return root;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* hit = findQuickItem(child, objectName)) return hit;
    }
    return nullptr;
}

QQuickItem* findItem(QObject* root, const QString& objectName) {
    if (!root) return nullptr;
    if (auto* item = qobject_cast<QQuickItem*>(root)) {
        if (QQuickItem* hit = findQuickItem(item, objectName)) return hit;
    } else if (auto* win = qobject_cast<QQuickWindow*>(root)) {
        if (QQuickItem* hit = findQuickItem(win->contentItem(), objectName)) return hit;
    }
    return root->findChild<QQuickItem*>(objectName);
}

QString createFixtureImage(const QDir& dir, const QString& name, const QColor& base) {
    QImage img(160, 120, QImage::Format_RGB888);
    img.fill(base);
    const QString path = dir.filePath(name);
    return img.save(path) ? path : QString();
}

void clickItemCenter(QQuickWindow* window, QQuickItem* item) {
    const QPointF scenePos = item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, scenePos.toPoint());
}

void sendTextKeys(QQuickWindow* window, const QString& text) {
    for (const QChar ch : text) {
        QTest::keyClick(window, ch.toLatin1());
    }
}

void scrollIntoView(QQuickItem* item) {
    for (QQuickItem* anc = item ? item->parentItem() : nullptr; anc != nullptr; anc = anc->parentItem()) {
        if (!anc->inherits("QQuickFlickable")) continue;
        const qreal vpH = anc->height();
        const qreal contentH = anc->property("contentHeight").toReal();
        if (vpH <= 0.0 || contentH <= vpH) break;
        const qreal curY = anc->property("contentY").toReal();
        const QPointF rel = item->mapToItem(anc, QPointF(0.0, 0.0));
        if (rel.y() < 12.0 || rel.y() + item->height() > vpH - 12.0) {
            const qreal targetY = std::clamp(curY + rel.y() - vpH * 0.35, static_cast<qreal>(0.0), std::max<qreal>(0.0, contentH - vpH));
            anc->setProperty("contentY", targetY);
            QCoreApplication::processEvents();
        }
        break;
    }
}

void clickAndType(QQuickWindow* window, QQuickItem* row, const QString& text) {
    scrollIntoView(row);
    auto* box = findItem(row, QStringLiteral("parameterRowValueBox"));
    QVERIFY(box != nullptr);
    clickItemCenter(window, box);
    QCoreApplication::processEvents();
    auto* input = findItem(row, QStringLiteral("parameterRowValueText"));
    QVERIFY(input != nullptr);
    QVERIFY(input->hasActiveFocus());
    sendTextKeys(window, text);
    QCoreApplication::processEvents();
}

}  // namespace

class ParameterInputTests final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    void testDirectInputClampingCommaEscTabArrowsUndoAndShortcuts() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString photoPath = createFixtureImage(QDir(tempDir.path()), QStringLiteral("p1.png"), QColor(120, 130, 140));
        QVERIFY(!photoPath.isEmpty());

        QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
        QQmlApplicationEngine engine;
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        window->resize(1440, 920);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
        window->requestActivate();
        QTest::qWait(50);

        auto* ctrl = window->property("controller").value<DevelopController*>();
        auto* dock = window->property("inspectorDock").value<QQuickItem*>();
        QVERIFY(ctrl != nullptr && dock != nullptr);
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        ctrl->setDataDir(dataDir);
        ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl->setPreviewLongEdge(240);
        ctrl->setAutoSaveTimerEnabled(false);
        ctrl->openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u, 15000);

        dock->setProperty("activeGroup", QStringLiteral("light"));
        QTest::qWait(60);

        auto* expRow = findItem(dock, QStringLiteral("exposureSliderRow"));
        auto* contrastRow = findItem(dock, QStringLiteral("contrastSliderRow"));
        QVERIFY(expRow != nullptr && contrastRow != nullptr);
        auto* expBox = findItem(expRow, QStringLiteral("parameterRowValueBox"));
        auto* expInput = findItem(expRow, QStringLiteral("parameterRowValueText"));
        auto* contrastInput = findItem(contrastRow, QStringLiteral("parameterRowValueText"));
        QVERIFY(expBox && expInput && contrastInput);

        // 1. 单击进入输入并全选现有数字；输入时 textInputFocused 为真，快捷键不抢按键。
        clickItemCenter(window, expBox);
        QTRY_VERIFY(expInput->hasActiveFocus());
        QCOMPARE(expInput->property("selectedText").toString(), expInput->property("text").toString());
        QVERIFY(window->property("textInputFocused").toBool());

        // 按 "g"（选片模式快捷键）和 "1"（100% 视图快捷键）均不得切走工作模式或缩放。
        const QString modeBefore = window->property("workspaceMode").toString();
        const bool fitBefore = ctrl->fitMode();
        QTest::keyClick(window, Qt::Key_G);
        QTest::keyClick(window, Qt::Key_1);
        QCoreApplication::processEvents();
        QCOMPARE(window->property("workspaceMode").toString(), modeBefore);
        QCOMPARE(ctrl->fitMode(), fitBefore);
        // 含非法字母 "g1"，回车应恢复原值且不增加撤销步。
        const int undoBeforeInvalid = ctrl->undoCount();
        QTest::keyClick(window, Qt::Key_Return);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv()) < 1e-4);
        QCOMPARE(ctrl->undoCount(), undoBeforeInvalid);
        QCOMPARE(expInput->property("text").toString(), QStringLiteral("0.00"));
        QVERIFY(!expInput->hasActiveFocus());

        // 2. 正常输入 + 逗号小数 + 回车生效 + 一步撤销。
        clickAndType(window, expRow, QStringLiteral("1,25"));
        QTest::keyClick(window, Qt::Key_Return);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - 1.25) < 1e-4);
        QCOMPARE(expInput->property("text").toString(), QStringLiteral("+1.25"));
        QCOMPARE(ctrl->undoCount(), undoBeforeInvalid + 1);

        // 一次输入对应一步撤销：撤销一次即回到 0.00。
        ctrl->undo();
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv()) < 1e-4);
        QCOMPARE(expInput->property("text").toString(), QStringLiteral("0.00"));

        // 3. 超出上下边界时取最近边界。
        clickAndType(window, expRow, QStringLiteral("99"));
        QTest::keyClick(window, Qt::Key_Return);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - ctrl->exposureMaxEv()) < 1e-4);

        clickAndType(window, expRow, QStringLiteral("-99"));
        QTest::keyClick(window, Qt::Key_Return);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - ctrl->exposureMinEv()) < 1e-4);

        // 4. Esc 放弃输入并恢复原值。
        clickAndType(window, expRow, QStringLiteral("2.5"));
        QTest::keyClick(window, Qt::Key_Escape);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - ctrl->exposureMinEv()) < 1e-4);
        QVERIFY(!expInput->hasActiveFocus());

        // 5. 点别处生效（点击画布区域）。
        clickAndType(window, expRow, QStringLiteral("0.5"));
        auto* canvas = findItem(window, QStringLiteral("editorCanvasArea"));
        QVERIFY(canvas != nullptr);
        clickItemCenter(window, canvas);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - 0.5) < 1e-4);
        QVERIFY(!expInput->hasActiveFocus());

        // 6. 上下方向键微调 & Shift+上下方向键大步（曝光：0.01 / 0.10 EV）。
        clickItemCenter(window, expBox);
        QTRY_VERIFY(expInput->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Up);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - 0.51) < 1e-4);
        QTest::keyClick(window, Qt::Key_Up, Qt::ShiftModifier);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - 0.61) < 1e-4);
        QTest::keyClick(window, Qt::Key_Down, Qt::ShiftModifier);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - 0.51) < 1e-4);
        QTest::keyClick(window, Qt::Key_Down);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - 0.50) < 1e-4);

        // 7. Tab 跳到下一项（对比度）并自动提交前一项、全选新一项；Shift+Tab 跳回曝光。
        sendTextKeys(window, QStringLiteral("0.75"));
        QTest::keyClick(window, Qt::Key_Tab);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->exposureEv() - 0.75) < 1e-4);
        QTRY_VERIFY(contrastInput->hasActiveFocus());
        QCOMPARE(contrastInput->property("selectedText").toString(), contrastInput->property("text").toString());

        sendTextKeys(window, QStringLiteral("20"));
        QTest::keyClick(window, Qt::Key_Backtab);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->contrast() - 0.20) < 1e-4);
        QTRY_VERIFY(expInput->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Escape);
        QCoreApplication::processEvents();

        // 8. 其他面板（含替换成 ParameterRow 的 HSL、颜色分级、几何、局部蒙版）都支持直接输入。
        dock->setProperty("activeGroup", QStringLiteral("color"));
        QTest::qWait(60);
        auto* hslRedRow = findItem(dock, QStringLiteral("hslAxisChannelRow_0"));
        auto* gradingHueRow = findItem(dock, QStringLiteral("gradingHueSliderRow"));
        QVERIFY(hslRedRow != nullptr && gradingHueRow != nullptr);
        clickAndType(window, hslRedRow, QStringLiteral("-25"));
        QTest::keyClick(window, Qt::Key_Return);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->hslValue(0, 0) - (-25.0)) < 1e-4);

        clickAndType(window, gradingHueRow, QStringLiteral("120"));
        QTest::keyClick(window, Qt::Key_Return);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->gradingShadows().value(QStringLiteral("hue")).toDouble() - 120.0) < 1e-4);

        dock->setProperty("activeGroup", QStringLiteral("geometry"));
        QTest::qWait(60);
        auto* straightenRow = findItem(dock, QStringLiteral("straightenSliderRow"));
        QVERIFY(straightenRow != nullptr);
        clickAndType(window, straightenRow, QStringLiteral("3,5"));
        QTest::keyClick(window, Qt::Key_Return);
        QCoreApplication::processEvents();
        QVERIFY(std::abs(ctrl->geometryState().value(QStringLiteral("straightenDegrees")).toDouble() - 3.5) < 1e-4);

        dock->setProperty("activeGroup", QStringLiteral("masks"));
        QTest::qWait(60);
        ctrl->localTools()->addLayerWithComponent(0);
        QTest::qWait(60);
        auto* localExpRow = findItem(dock, QStringLiteral("localExposureRow"));
        QVERIFY(localExpRow != nullptr);
        clickAndType(window, localExpRow, QStringLiteral("-0,5"));
        QTest::keyClick(window, Qt::Key_Return);
        QCoreApplication::processEvents();
        const QVariantMap adj = ctrl->localTools()->selectedLayer().value(QStringLiteral("adjustments")).toMap();
        QVERIFY(std::abs(adj.value(QStringLiteral("exposureEv")).toDouble() - (-0.5)) < 1e-4);

        window->close();
        SharedEditStore::releaseForDataDir(dataDir);
    }

    void testPendingInputLifecycleOnPhotoSwitchPanelSwitchUndoExportAndTakeover() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString p1 = createFixtureImage(QDir(tempDir.path()), QStringLiteral("a.png"), QColor(90, 100, 110));
        const QString p2 = createFixtureImage(QDir(tempDir.path()), QStringLiteral("b.png"), QColor(140, 120, 100));
        QVERIFY(!p1.isEmpty() && !p2.isEmpty());

        QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
        QQmlApplicationEngine engine;
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        window->resize(1440, 920);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
        window->requestActivate();
        QTest::qWait(50);

        auto* ctrl = window->property("controller").value<DevelopController*>();
        auto* dock = window->property("inspectorDock").value<QQuickItem*>();
        QVERIFY(ctrl != nullptr && dock != nullptr);
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        ctrl->setDataDir(dataDir);
        ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl->setPreviewLongEdge(240);
        ctrl->setAutoSaveTimerEnabled(false);
        ctrl->openFile(p1);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u, 15000);

        dock->setProperty("activeGroup", QStringLiteral("light"));
        QTest::qWait(60);
        auto* expRow = findItem(dock, QStringLiteral("exposureSliderRow"));
        auto* expInput = findItem(expRow, QStringLiteral("parameterRowValueText"));
        QVERIFY(expRow && expInput);

        // 1. 输入到一半时换照片：提交到原照片并保存，绝不写进第二张照片。
        clickAndType(window, expRow, QStringLiteral("1.75"));
        QVERIFY(expInput->hasActiveFocus());
        ctrl->openFile(p2);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->currentPath().endsWith(QStringLiteral("b.png")) && ctrl->settledEpoch() >= 1u, 15000);
        QVERIFY(!expInput->hasActiveFocus());
        QVERIFY(std::abs(ctrl->exposureEv()) < 1e-4);

        // 切回第一张照片，确认 1.75 已写进第一张。
        ctrl->openFile(p1);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->currentPath().endsWith(QStringLiteral("a.png")) && ctrl->settledEpoch() >= 1u, 15000);
        QVERIFY(std::abs(ctrl->exposureEv() - 1.75) < 1e-4);

        // 2. 输入到一半时切面板：放弃未提交草稿，不保留脏值，也不留焦点在隐藏框里。
        clickAndType(window, expRow, QStringLiteral("3.5"));
        QVERIFY(expInput->hasActiveFocus());
        dock->setProperty("activeGroup", QStringLiteral("color"));
        QCoreApplication::processEvents();
        QVERIFY(!expInput->hasActiveFocus());
        QVERIFY(std::abs(ctrl->exposureEv() - 1.75) < 1e-4);

        // 3. 输入到一半时撤销：先放弃草稿再撤销，不会留下半截数字。
        dock->setProperty("activeGroup", QStringLiteral("light"));
        QTest::qWait(40);
        ctrl->setContrast(0.3, false);
        QVERIFY(std::abs(ctrl->contrast() - 0.3) < 1e-4);
        clickAndType(window, expRow, QStringLiteral("-2.5"));
        QVERIFY(expInput->hasActiveFocus());
        ctrl->undo();
        QCoreApplication::processEvents();
        QVERIFY(!expInput->hasActiveFocus());
        QVERIFY(std::abs(ctrl->exposureEv() - 1.75) < 1e-4);
        QVERIFY(std::abs(ctrl->contrast()) < 1e-4);
        QCOMPARE(expInput->property("text").toString(), QStringLiteral("+1.75"));

        // 4. 输入到一半时导出：先提交有效数字，导出使用新值。
        clickAndType(window, expRow, QStringLiteral("0.85"));
        QVERIFY(expInput->hasActiveFocus());
        const QString exportOut = tempDir.filePath(QStringLiteral("out.jpg"));
        QSignalSpy exportSpy(ctrl, &DevelopController::exportFinished);
        ctrl->startExport(exportOut, 0, 0, 90, 0, 320, 0, false, false);
        QTRY_VERIFY_WITH_TIMEOUT(exportSpy.count() >= 1, 15000);
        QVERIFY(!expInput->hasActiveFocus());
        QVERIFY(std::abs(ctrl->exposureEv() - 0.85) < 1e-4);
        QVERIFY(QFileInfo::exists(exportOut));

        // 5. 输入到一半时助手接管：放弃未提交草稿并释放焦点。
        clickAndType(window, expRow, QStringLiteral("4.0"));
        QVERIFY(expInput->hasActiveFocus());
        ParameterInputGuard::cancelPendingInputs();
        QCoreApplication::processEvents();
        QVERIFY(!expInput->hasActiveFocus());
        QVERIFY(std::abs(ctrl->exposureEv() - 0.85) < 1e-4);

        window->close();
        SharedEditStore::releaseForDataDir(dataDir);
    }
};

QTEST_MAIN(ParameterInputTests)
#include "parameter_input_tests.moc"
