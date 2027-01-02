#include "tone_curve_test_helpers.h"
#include "Bridge/CurveColorTypes.h"
#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/LocalTools/LocalToolsController.h"
#include "Bridge/Store/SharedEditStore.h"
#include "Bridge/Ui/LocalMaskCurveController.h"
#include "Bridge/Ui/ParameterInputGuard.h"
#include "Bridge/Ui/ToneCurveController.h"
#include "Bridge/Ui/ToneCurveInteraction.h"
#include "Viewport/ToneCurveCanvasItem.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <cmath>
#include <functional>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

using namespace rawlab;
using namespace rawlab::test_helpers;

class ToneCurvePanelTests final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    // 240-curve-rules.md 第 8 节全部跨平台标准输入输出数值核对
    void testCrossPlatformNumericContracts();

    // 点曲线交互：曲线上原地加点零跳变、拖出删除与拖回恢复、双击删除、端点自由 x/y 移动
    void testPointSessionAddWithoutJumpDragOutAndDoubleTap();

    // 旧 S 曲线延迟五点换算、点击节点不移动不换算、一步撤销恢复原数值与像素、Esc 取消拖动
    void testLegacySCurveDeferredMaterializationSingleUndoAndEscCancel();

    // 完整 QML 面板：顶栏五图标、预设下拉、坐标框输入与换照片先提交、右键菜单、Ctrl+左右键与蒙版曲线
    void testQmlPanelCoordinateInputsContextMenuKeyboardAndLocalMaskCurve();

    // 回调执行期间不重入 configureSessions()、换标签/换图层/换照片后首次拖动落点正确、参数曲线菜单“全部重置”只重置参数曲线
    void testCallbackNonReentrancySwitchRoutingAndParametricMenuReset();

    // 渲染逐字节一致性（全局曲线与局部蒙版曲线）
    void testCurveRenderingByteParity();

    // 最窄 280px 调整栏 6 种语言（含德文）点曲线、参数曲线与局部蒙版曲线无溢出无截断
    void testNarrow280pxSixLocalesNoTruncation_data();
    void testNarrow280pxSixLocalesNoTruncation();
};

void ToneCurvePanelTests::testCrossPlatformNumericContracts() {
    // 1. 预设点归一化坐标（保留 8 位核对）与 1e-6 容差检测
    const ToneCurveShape med = toneCurvePresetShape(ToneCurvePointPreset::MediumContrast);
    QCOMPARE(med.points.size(), size_t{6});
    const double expectedMed[6][2] = {
        {0.0, 0.0},
        {0.12549020, 0.08627451},
        {0.25098039, 0.21960784},
        {0.50196078, 0.50196078},
        {0.75294118, 0.76862745},
        {1.0, 1.0},
    };
    for (size_t i = 0; i < 6u; ++i) {
        QVERIFY(std::abs(med.points[i].x - expectedMed[i][0]) < 5e-8);
        QVERIFY(std::abs(med.points[i].y - expectedMed[i][1]) < 5e-8);
    }
    QCOMPARE(detectToneCurvePointPreset(med, 0.0), ToneCurvePointPreset::MediumContrast);

    ToneCurveShape medDrifted = med;
    medDrifted.points[2].y = 0.219609;  // 差 1.16e-6 > 1e-6 -> 须变为自定义
    QCOMPARE(detectToneCurvePointPreset(medDrifted, 0.0), ToneCurvePointPreset::Custom);

    const ToneCurveShape strong = toneCurvePresetShape(ToneCurvePointPreset::StrongContrast);
    QCOMPARE(strong.points.size(), size_t{6});
    const double expectedStrong[6][2] = {
        {0.0, 0.0},
        {0.12549020, 0.06274510},
        {0.25098039, 0.19607843},
        {0.50196078, 0.50196078},
        {0.75294118, 0.79215686},
        {1.0, 1.0},
    };
    for (size_t i = 0; i < 6u; ++i) {
        QVERIFY(std::abs(strong.points[i].x - expectedStrong[i][0]) < 5e-8);
        QVERIFY(std::abs(strong.points[i].y - expectedStrong[i][1]) < 5e-8);
    }
    QCOMPARE(detectToneCurvePointPreset(strong, 0.0), ToneCurvePointPreset::StrongContrast);
    QCOMPARE(detectToneCurvePointPreset(ToneCurveShape::legacy(), 0.0), ToneCurvePointPreset::Linear);
    QCOMPARE(detectToneCurvePointPreset(ToneCurveShape::identityCustom(), 0.0), ToneCurvePointPreset::Linear);
    QCOMPARE(detectToneCurvePointPreset(ToneCurveShape::legacy(), 15.0), ToneCurvePointPreset::Custom);

    // 2. SDR 旧 S 曲线 5 点换算
    struct SdrCase {
        double pct;
        double y[5];
    };
    const SdrCase sdrCases[] = {
        {25.0,  {0.0, 0.21210709, 0.50947323, 0.78789291, 1.0}},
        {50.0,  {0.0, 0.16294494, 0.52176376, 0.83705506, 1.0}},
        {-40.0, {0.0, 0.31660426, 0.48334894, 0.68339574, 1.0}},
        {100.0, {0.0, 0.05000000, 0.55000000, 0.95000000, 1.0}},
    };
    const double expectedX[5] = {0.0, 0.25, 0.5, 0.75, 1.0};
    for (const auto& c : sdrCases) {
        const ToneCurveShape s = toneCurveFromLegacySCurve(c.pct, false);
        QCOMPARE(s.points.size(), size_t{5});
        for (size_t i = 0; i < 5u; ++i) {
            QCOMPARE(s.points[i].x, expectedX[i]);
            QVERIFY2(std::abs(s.points[i].y - c.y[i]) < 5e-8,
                     qPrintable(QStringLiteral("pct=%1 i=%2 got=%3 exp=%4")
                                    .arg(c.pct).arg(i).arg(s.points[i].y, 0, 'f', 8).arg(c.y[i], 0, 'f', 8)));
        }
    }

    // 3. HDR 旧 S 曲线 5 点换算
    const ToneCurveShape hdr14 = toneCurveFromLegacySCurve(14.0, true);
    QCOMPARE(hdr14.points.size(), size_t{5});
    QVERIFY(std::abs(hdr14.points[1].y - 0.24125000) < 1e-9);
    QVERIFY(std::abs(hdr14.points[2].y - 0.50000000) < 1e-9);
    QVERIFY(std::abs(hdr14.points[3].y - 0.75875000) < 1e-9);

    const ToneCurveShape hdrNeg80 = toneCurveFromLegacySCurve(-80.0, true);
    QVERIFY(std::abs(hdrNeg80.points[1].y - 0.30000000) < 1e-9);
    QVERIFY(std::abs(hdrNeg80.points[2].y - 0.50000000) < 1e-9);
    QVERIFY(std::abs(hdrNeg80.points[3].y - 0.70000000) < 1e-9);

    // 4. 点曲线中途切慢速（不取消、不跳变）
    double fakeTime = 1.0;
    ToneCurveShape pointShape = ToneCurveShape::identityCustom().inserting(0.40, 0.40);
    int selPt = 1;
    ToneCurvePointSession ptSession([&] { return fakeTime; });
    ToneCurvePointCallbacks pcb{};
    pcb.scope = QStringLiteral("unit.pt");
    pcb.readShape = [&] { return pointShape; };
    pcb.readSelected = [&] { return selPt; };
    pcb.selectPoint = [&](int idx) { selPt = idx; };
    pcb.changeShape = [&](const ToneCurveShape& next, bool) { pointShape = next; };
    ptSession.configure(pcb);

    QVERIFY(ptSession.begin(0.40, 0.40, 0.05, 0.05, false));
    ptSession.move(0.50, 0.60, false);
    QVERIFY(std::abs(pointShape.points[1].x - 0.50) < 1e-9);
    QVERIFY(std::abs(pointShape.points[1].y - 0.60) < 1e-9);

    ptSession.setFine(true);  // 按下 Shift 不动 -> 零跳变
    QVERIFY(std::abs(pointShape.points[1].x - 0.50) < 1e-9);
    QVERIFY(std::abs(pointShape.points[1].y - 0.60) < 1e-9);

    ptSession.move(0.50, 0.80, true);  // 慢速 0.25x -> +0.05 -> 0.65
    QVERIFY(std::abs(pointShape.points[1].x - 0.50) < 1e-9);
    QVERIFY(std::abs(pointShape.points[1].y - 0.65) < 1e-9);

    ptSession.move(0.50, 0.75, false);  // 松开 Shift 拖到 0.75 -> -0.05 -> 0.60
    QVERIFY(std::abs(pointShape.points[1].x - 0.50) < 1e-9);
    QVERIFY(std::abs(pointShape.points[1].y - 0.60) < 1e-9);
    ptSession.end();

    // 5. 方向键步进（Up 2 次 + Shift+Up 1 次 -> 0.5 + 12/255 = 0.5470588235294118 -> SDR 显示 140）
    pointShape = ToneCurveShape::identityCustom().inserting(0.5, 0.5);
    selPt = 1;
    QVERIFY(ptSession.key(0.0, 1.0, false, false));
    QVERIFY(ptSession.key(0.0, 1.0, false, false));
    QVERIFY(ptSession.key(0.0, 1.0, true, false));
    QVERIFY(std::abs(pointShape.points[1].y - (0.5 + 12.0 / 255.0)) < 1e-12);
    QCOMPARE(normToSdrByte(pointShape.points[1].y), 140);

    // 未选中点时按 Delete 无动作；选中端点按 Delete 无动作
    selPt = -1;
    QVERIFY(!ptSession.key(0.0, 0.0, false, true));
    QCOMPARE(pointShape.points.size(), size_t{3});
    selPt = 0;
    QVERIFY(!ptSession.key(0.0, 0.0, false, true));
    QCOMPARE(pointShape.points.size(), size_t{3});

    // 6. 参数曲线上下拖与中途切慢速
    ToneCurveParametricState param{};
    int selSplit = -1;
    int activeBand = -1;
    ToneCurveParametricSession paramSession([&] { return fakeTime; });
    ToneCurveParametricCallbacks mcb{};
    mcb.scope = QStringLiteral("unit.param");
    mcb.readParametric = [&] { return param; };
    mcb.readSelectedSplit = [&] { return selSplit; };
    mcb.selectSplit = [&](int s) { selSplit = s; };
    mcb.activeBandChanged = [&](int b) { activeBand = b; };
    mcb.changeParametric = [&](const ToneCurveParametricState& next, bool) { param = next; };
    paramSession.configure(mcb);

    QVERIFY(paramSession.begin(0.35, 0.40, 0.04, 0.04, false));
    QCOMPARE(activeBand, static_cast<int>(ToneCurveParametricBand::Darks));
    paramSession.move(0.35, 0.475, false);  // dy = +0.075, A = 0.15 -> +50.0
    QVERIFY(std::abs(param.darks - 50.0f) < 1e-4f);
    paramSession.move(0.35, 0.535, true);   // dy = +0.06, 0.25x -> +10.0 -> +60.0
    QVERIFY(std::abs(param.darks - 60.0f) < 1e-4f);
    paramSession.end();
    QCOMPARE(activeBand, -1);

    // 7. 分割点边界钳位与双击复位
    param = ToneCurveParametricState{};
    QVERIFY(paramSession.begin(0.25, 0.01, 0.04, 0.04, false));
    QCOMPARE(selSplit, static_cast<int>(ToneCurveParametricSplit::Shadow));
    paramSession.move(0.60, 0.01, false);
    QVERIFY(std::abs(param.splitShadow - 0.45f) < 1e-5f);
    paramSession.end();

    // 双击复位 splitShadow -> 0.25
    fakeTime += 0.10;
    QVERIFY(paramSession.begin(0.45, 0.01, 0.04, 0.04, false));
    paramSession.end();
    fakeTime += 0.12;
    QVERIFY(!paramSession.begin(0.45, 0.01, 0.04, 0.04, false));
    QVERIFY(paramSession.didJustResetOnBegin());
    QVERIFY(std::abs(param.splitShadow - 0.25f) < 1e-5f);

    // 先设 split_midtone = 0.30，再拖 split_shadow 到 0.40 -> 钳位在 0.28（round4 零容差边界为 0.2799，显示 28%）
    param = settingParametricSplit(ToneCurveParametricState{}, ToneCurveParametricSplit::Midtone, 0.30);
    QVERIFY(std::abs(param.splitMidtone - 0.30f) < 1e-5f);
    fakeTime += 1.0;
    QVERIFY(paramSession.begin(0.25, 0.01, 0.04, 0.04, false));
    paramSession.move(0.40, 0.01, false);
    QVERIFY(std::abs(param.splitShadow - 0.28f) <= 1.5e-4f);
    QCOMPARE(std::lround(param.splitShadow * 100.0f), 28L);
    const QJsonObject splitJson = param.toJson();
    QVERIFY(splitJson.value(QStringLiteral("split_shadow")).toDouble() + 0.02 <=
            splitJson.value(QStringLiteral("split_midtone")).toDouble());
    paramSession.end();

    // 8. 坐标换算（SDR 0..255 与 HDR EV）
    QCOMPARE(normToSdrByte(186.0 / 255.0), 186);
    QCOMPARE(formatToneCurveCoordinate(186.0 / 255.0, false, false), QStringLiteral("186"));
    QCOMPARE(formatToneCurveCoordinate(0.25, true, true), QStringLiteral("-4.00 EV"));
    QCOMPARE(formatToneCurveCoordinate(0.50, true, true), QStringLiteral("0.00 EV"));
    QCOMPARE(formatToneCurveCoordinate(0.8125, true, true), QStringLiteral("+5.00 EV"));
}

void ToneCurvePanelTests::testPointSessionAddWithoutJumpDragOutAndDoubleTap() {
    double fakeTime = 10.0;
    ToneCurveShape shape = toneCurvePresetShape(ToneCurvePointPreset::MediumContrast);
    int selected = -1;
    ToneCurvePointSession session([&] { return fakeTime; });
    ToneCurvePointCallbacks cb{};
    cb.scope = QStringLiteral("unit.jump");
    cb.readShape = [&] { return shape; };
    cb.readSelected = [&] { return selected; };
    cb.selectPoint = [&](int idx) { selected = idx; };
    cb.changeShape = [&](const ToneCurveShape& next, bool) { shape = next; };
    session.configure(cb);

    // 1. 点击远离曲线的空白处 (x=0.38, y=0.90)：必须在曲线当前 x=0.38 纵坐标原地落点，不跳到 0.90
    const double expectedYAt038 = evaluateSinglePointCurveY(shape, 0.38);
    QVERIFY(std::abs(expectedYAt038 - 0.90) > 0.3);
    QVERIFY(session.begin(0.38, 0.90, 0.03, 0.03, false));
    QCOMPARE(shape.points.size(), size_t{7});
    QVERIFY(selected >= 1 && selected < 6);
    QVERIFY(std::abs(shape.points[static_cast<size_t>(selected)].x - 0.38) < 1e-12);
    QVERIFY(std::abs(shape.points[static_cast<size_t>(selected)].y - expectedYAt038) < 1e-12);

    // 2. 拖出画布外 (y = 1.15 > 1.12) 临时删除；未松手拖回立即恢复
    session.move(0.38, 1.15, false);
    QCOMPARE(shape.points.size(), size_t{6});
    session.move(0.38, 0.92, false);
    QCOMPARE(shape.points.size(), size_t{7});
    // 再次拖出并松手 -> 正式删除
    session.move(-0.15, 0.50, false);
    session.end();
    QCOMPARE(shape.points.size(), size_t{6});

    // 3. 双击控制点删除；剩直线时收回 legacy 且清空选中
    shape = ToneCurveShape::identityCustom().inserting(0.50, 0.65);
    QCOMPARE(shape.points.size(), size_t{3});
    fakeTime += 1.0;
    QVERIFY(session.begin(0.50, 0.65, 0.04, 0.04, false));
    session.end();
    fakeTime += 0.15;
    QVERIFY(!session.begin(0.50, 0.65, 0.04, 0.04, false));
    QVERIFY(session.didJustDeleteOnBegin());
    QCOMPARE(shape.mode, ToneCurveMode::Legacy);
    QVERIFY(shape.points.empty());
    QCOMPARE(selected, -1);

    // 4. 首尾端点 x 与 y 均可自由移动，且受相邻点 1 ULP 严格递增钳位
    shape = ToneCurveShape::identityCustom();
    shape = shape.moving(0, 0.08, 0.12).moving(1, 0.92, 0.88);
    QVERIFY(shape.isValid());
    QVERIFY(std::abs(shape.points[0].x - 0.08) < 1e-12);
    QVERIFY(std::abs(shape.points[0].y - 0.12) < 1e-12);
    QVERIFY(std::abs(shape.points[1].x - 0.92) < 1e-12);
    QVERIFY(std::abs(shape.points[1].y - 0.88) < 1e-12);
}

void ToneCurvePanelTests::testLegacySCurveDeferredMaterializationSingleUndoAndEscCancel() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString photoPath = createGradientFixture(QDir(tempDir.path()), QStringLiteral("legacy_s.png"));
    QVERIFY(!photoPath.isEmpty());
    const QString dataDir = tempDir.filePath(QStringLiteral("data"));

    // 预写入一张带旧 S 曲线 (+35%) 的存档记录
    {
        EditStoreBridge store;
        store.setDataDir(dataDir);
        DarkroomState seed{};
        seed.params.rasterInput = true;
        seed.params.sCurve = 0.35f;
        QVERIFY(store.savePhotoEdit(photoPath, seed, true));
    }

    QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
    QQmlApplicationEngine engine;
    QList<QQmlError> warnings;
    connect(&engine, &QQmlApplicationEngine::warnings, this, [&](const QList<QQmlError>& errs) {
        warnings.append(errs);
    });
    engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
    QVERIFY(!engine.rootObjects().isEmpty());
    QVERIFY2(warnings.isEmpty(), "Unexpected QML warnings");

    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    QVERIFY(window != nullptr);
    window->resize(1360, 880);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));

    auto* ctrl = window->property("controller").value<DevelopController*>();
    auto* dock = window->property("inspectorDock").value<QQuickItem*>();
    QVERIFY(ctrl != nullptr && dock != nullptr);
    ctrl->setDataDir(dataDir);
    ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
    ctrl->setPreviewLongEdge(240);
    ctrl->setAutoSaveTimerEnabled(false);
    ctrl->openFile(photoPath);
    QVERIFY(waitSettled(*ctrl));

    const QImage originalLegacyPixels = ctrl->latestFrame()->image;
    QVERIFY(std::abs(ctrl->sCurve() - 0.35) < 1e-5);
    QVERIFY(!ctrl->toneCurveMasterCustom());
    QCOMPARE(ctrl->curveUi()->activeTab(), 1);
    QVERIFY(ctrl->curveUi()->isTabModified(1));
    QCOMPARE(ctrl->curveUi()->pointPreset(), static_cast<int>(ToneCurvePointPreset::Custom));
    QCOMPARE(ctrl->curveUi()->selectedPoint(), -1);
    QCOMPARE(ctrl->undoCount(), 0);

    dock->setProperty("activeGroup", QStringLiteral("light"));
    QTest::qWait(40);
    auto* canvas = findItem(dock, QStringLiteral("toneCurveCanvas"));
    QVERIFY(canvas != nullptr);

    // 1. 点击 5 个换算节点之一 (x = 0.25) 但不移动就松手：不换算、不记撤销
    const ToneCurveShape fivePt = toneCurveFromLegacySCurve(35.0, false);
    const QPointF node1Px = canvasNormToLocal(canvas, fivePt.points[1].x, fivePt.points[1].y);
    sendMouse(canvas, QEvent::MouseButtonPress, node1Px, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseButtonRelease, node1Px, Qt::LeftButton, Qt::NoButton);
    QVERIFY(std::abs(ctrl->sCurve() - 0.35) < 1e-5);
    QVERIFY(!ctrl->toneCurveMasterCustom());
    QCOMPARE(ctrl->undoCount(), 0);

    // 2. 拖动节点触发换算，但中途按 Esc 取消：恢复原 S 曲线且不记撤销
    const QPointF dragMidPx = canvasNormToLocal(canvas, 0.25, fivePt.points[1].y + 0.12);
    sendMouse(canvas, QEvent::MouseButtonPress, node1Px, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, dragMidPx, Qt::NoButton, Qt::LeftButton);
    QVERIFY(ctrl->toneCurveMasterCustom());
    QCOMPARE(ctrl->sCurve(), 0.0);
    QTest::keyClick(window, Qt::Key_Escape);
    QCoreApplication::processEvents();
    QVERIFY(std::abs(ctrl->sCurve() - 0.35) < 1e-5);
    QVERIFY(!ctrl->toneCurveMasterCustom());
    QCOMPARE(ctrl->undoCount(), 0);

    // 3. 拖动节点触发换算后再拖回起点：一旦换算就保持 5 点状态，绝不能退回直线；随后拖到新位置松手合并为 1 步撤销
    const QPointF dragEndPx = canvasNormToLocal(canvas, 0.28, fivePt.points[1].y + 0.14);
    sendMouse(canvas, QEvent::MouseButtonPress, node1Px, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, dragMidPx, Qt::NoButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, node1Px, Qt::NoButton, Qt::LeftButton);
    QVERIFY(ctrl->toneCurveMasterCustom());
    QCOMPARE(ctrl->sCurve(), 0.0);
    QCOMPARE(ctrl->darkroomState().params.toneCurve.master.points.size(), size_t{5});
    QVERIFY(std::abs(ctrl->darkroomState().params.toneCurve.master.points[1].y - fivePt.points[1].y) < 1e-5);
    sendMouse(canvas, QEvent::MouseMove, dragEndPx, Qt::NoButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseButtonRelease, dragEndPx, Qt::LeftButton, Qt::NoButton);
    QVERIFY(waitSettled(*ctrl));
    QVERIFY(ctrl->toneCurveMasterCustom());
    QCOMPARE(ctrl->sCurve(), 0.0);
    QCOMPARE(ctrl->darkroomState().params.toneCurve.master.points.size(), size_t{5});
    QCOMPARE(ctrl->undoCount(), 1);
    QVERIFY(!imagesByteIdentical(originalLegacyPixels, ctrl->latestFrame()->image));

    ctrl->undo();
    QVERIFY(waitSettled(*ctrl));
    QCOMPARE(ctrl->undoCount(), 0);
    QVERIFY(std::abs(ctrl->sCurve() - 0.35) < 1e-5);
    QVERIFY(!ctrl->toneCurveMasterCustom());
    QVERIFY(imagesByteIdentical(originalLegacyPixels, ctrl->latestFrame()->image));

    window->close();
    SharedEditStore::releaseForDataDir(dataDir);
}

void ToneCurvePanelTests::testQmlPanelCoordinateInputsContextMenuKeyboardAndLocalMaskCurve() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString photoA = createGradientFixture(QDir(tempDir.path()), QStringLiteral("photo_a.png"));
    const QString photoB = createGradientFixture(QDir(tempDir.path()), QStringLiteral("photo_b.png"));
    QVERIFY(!photoA.isEmpty() && !photoB.isEmpty());
    const QString dataDir = tempDir.filePath(QStringLiteral("data"));

    // Photo B 预写入仅参数曲线调过（验证换照片默认进参数曲线页）
    {
        EditStoreBridge store;
        store.setDataDir(dataDir);
        DarkroomState stB{};
        stB.params.rasterInput = true;
        stB.params.toneCurve.parametric.darks = -24.0f;
        QVERIFY(store.savePhotoEdit(photoB, stB, true));
    }

    QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
    QQmlApplicationEngine engine;
    engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
    QVERIFY(!engine.rootObjects().isEmpty());
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    QVERIFY(window != nullptr);
    window->resize(1400, 1280);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));
    window->requestActivate();
    QTest::qWait(40);

    auto* ctrl = window->property("controller").value<DevelopController*>();
    auto* dock = window->property("inspectorDock").value<QQuickItem*>();
    QVERIFY(ctrl != nullptr && dock != nullptr);
    ctrl->setDataDir(dataDir);
    ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
    ctrl->setPreviewLongEdge(240);
    ctrl->setAutoSaveTimerEnabled(false);
    ctrl->openFile(photoA);
    QVERIFY(waitSettled(*ctrl));

    dock->setProperty("activeGroup", QStringLiteral("light"));
    QTest::qWait(50);

    // 旧控件必须全部消失，画布必须为 1:1 正方形
    QVERIFY(findItem(dock, QStringLiteral("sCurveSliderRow")) == nullptr);
    QVERIFY(findItem(dock, QStringLiteral("resetToneCurveButton")) == nullptr);
    QVERIFY(findItem(dock, QStringLiteral("pointCurveTabButton")) == nullptr);
    QVERIFY(findItem(dock, QStringLiteral("paramSplitShadowRow")) == nullptr);

    verifyIconsRowCentered(dock, QStringLiteral("normal"));
    auto* canvas = findItem(dock, QStringLiteral("toneCurveCanvas"));
    QVERIFY(canvas != nullptr);
    QVERIFY(canvas->width() > 200.0 && canvas->width() <= 340.0);
    QVERIFY(std::abs(canvas->width() - canvas->height()) < 1.0);
    QCOMPARE(ctrl->curveUi()->activeTab(), 1);
    QCOMPARE(ctrl->curveUi()->selectedPoint(), -1);

    // 1. 预设下拉切换中对比度 -> 6 个点，再微调变成“自定义”
    ctrl->curveUi()->applyPointPreset(1);
    QCOMPARE(ctrl->curveUi()->pointPreset(), 1);
    QCOMPARE(ctrl->darkroomState().params.toneCurve.master.points.size(), size_t{6});

    // 2. Ctrl+Right 键盘切换选中点（不靠鼠标），方向键微调，Delete 删除中间点
    canvas->forceActiveFocus();
    QTRY_VERIFY(canvas->hasActiveFocus());
    QTest::keyClick(window, Qt::Key_Right, Qt::ControlModifier);  // index 0
    QCOMPARE(ctrl->curveUi()->selectedPoint(), 0);
    QTest::keyClick(window, Qt::Key_Right, Qt::ControlModifier);  // index 1 (32, 22)
    QCOMPARE(ctrl->curveUi()->selectedPoint(), 1);
    QCOMPARE(ctrl->curveUi()->selectedInputByte(), 32);
    QCOMPARE(ctrl->curveUi()->selectedOutputByte(), 22);

    // 右键控制点只弹菜单不直接删点；正在拖动时按右键先取消拖动（点 1 的后邻点纵坐标为 56/255）
    const QPointF pt1Px = canvasNormToLocal(canvas, 32.0 / 255.0, 22.0 / 255.0);
    sendMouse(canvas, QEvent::MouseButtonPress, pt1Px, Qt::LeftButton, Qt::LeftButton);
    sendMouse(canvas, QEvent::MouseMove, canvasNormToLocal(canvas, 32.0 / 255.0, 50.0 / 255.0), Qt::NoButton, Qt::LeftButton);
    QVERIFY(ctrl->curveUi()->selectedOutputByte() >= 48);
    sendMouse(canvas, QEvent::MouseButtonPress, pt1Px, Qt::RightButton, Qt::RightButton);
    sendMouse(canvas, QEvent::MouseButtonRelease, pt1Px, Qt::RightButton, Qt::NoButton);
    QCoreApplication::processEvents();
    // 拖动已被取消恢复回 22，且点未被直接删除（仍为 6 个点）
    QCOMPARE(ctrl->darkroomState().params.toneCurve.master.points.size(), size_t{6});
    QCOMPARE(ctrl->curveUi()->selectedOutputByte(), 22);
    if (auto* menu = window->findChild<QObject*>(QStringLiteral("toneCurveContextMenu"))) {
        QVERIFY(menu->property("opened").toBool());
        QMetaObject::invokeMethod(menu, "close");
    }

    // 3. 输入 / 输出数字框编辑：输入 186 / 212，测试未回车时换照片自动提交到旧照片，且新照片按规则进参数曲线页
    ctrl->curveUi()->setSelectedPointFromCanvas(4);  // (192, 196)
    QCoreApplication::processEvents();
    auto* inBox = findItem(dock, QStringLiteral("curveInputField_box"));
    auto* inText = findItem(dock, QStringLiteral("curveInputField_text"));
    auto* outText = findItem(dock, QStringLiteral("curveOutputField_text"));
    QVERIFY(inBox && inText && outText);

    const QPointF inScene = inBox->mapToScene(QPointF(inBox->width() * 0.5, inBox->height() * 0.5));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, inScene.toPoint());
    QTRY_VERIFY(inText->hasActiveFocus());
    QVERIFY(window->property("textInputFocused").toBool());
    for (const QChar c : QStringLiteral("186")) QTest::keyClick(window, c.toLatin1());
    QTest::keyClick(window, Qt::Key_Tab);
    QCoreApplication::processEvents();
    QCOMPARE(ctrl->curveUi()->selectedInputByte(), 186);
    QTRY_VERIFY(outText->hasActiveFocus());
    for (const QChar c : QStringLiteral("212")) QTest::keyClick(window, c.toLatin1());
    // 不按回车直接换到 photoB -> 212 必须先提交保存到 photoA，且 photoB 默认打开参数曲线页 (tab 0)
    ctrl->openFile(photoB);
    QVERIFY(waitSettled(*ctrl));
    QCOMPARE(ctrl->curveUi()->activeTab(), 0);
    QVERIFY(ctrl->curveUi()->isParametric());

    ctrl->openFile(photoA);
    QVERIFY(waitSettled(*ctrl));
    QCOMPARE(ctrl->curveUi()->activeTab(), 1);
    QCOMPARE(normToSdrByte(ctrl->darkroomState().params.toneCurve.master.points[4].x), 186);
    QCOMPARE(normToSdrByte(ctrl->darkroomState().params.toneCurve.master.points[4].y), 212);

    // 4. 局部蒙版曲线：常驻正方形、0–255 坐标框、拖动 + Esc 取消 + 一步撤销，旧“2 点直线 custom”不动时不改写存档
    dock->setProperty("activeGroup", QStringLiteral("masks"));
    QTest::qWait(50);
    QCOMPARE(ctrl->localTools()->addLayerWithComponent(static_cast<int>(MaskComponentKind::RadialGradient)), 0);
    QTest::qWait(40);
    auto* localCanvas = findItem(dock, QStringLiteral("localToneCurveCanvas"));
    auto* localOutBox = findItem(dock, QStringLiteral("localCurveOutputField_box"));
    auto* localOutText = findItem(dock, QStringLiteral("localCurveOutputField_text"));
    QVERIFY(localCanvas && localOutBox && localOutText);
    QVERIFY(std::abs(localCanvas->width() - localCanvas->height()) < 1.0);

    const int undoBeforeMaskCurve = ctrl->undoCount();
    sendMouse(localCanvas, QEvent::MouseButtonPress, canvasNormToLocal(localCanvas, 0.50, 0.50), Qt::LeftButton, Qt::LeftButton);
    sendMouse(localCanvas, QEvent::MouseMove, canvasNormToLocal(localCanvas, 0.50, 0.72), Qt::NoButton, Qt::LeftButton);
    QTest::keyClick(window, Qt::Key_Escape);
    QCoreApplication::processEvents();
    QCOMPARE(ctrl->undoCount(), undoBeforeMaskCurve);
    QVERIFY(!ctrl->localTools()->maskCurve()->isModified());

    sendMouse(localCanvas, QEvent::MouseButtonPress, canvasNormToLocal(localCanvas, 0.50, 0.50), Qt::LeftButton, Qt::LeftButton);
    sendMouse(localCanvas, QEvent::MouseMove, canvasNormToLocal(localCanvas, 0.50, 0.75), Qt::NoButton, Qt::LeftButton);
    sendMouse(localCanvas, QEvent::MouseButtonRelease, canvasNormToLocal(localCanvas, 0.50, 0.75), Qt::LeftButton, Qt::NoButton);
    QCOMPARE(ctrl->undoCount(), undoBeforeMaskCurve + 1);
    QVERIFY(ctrl->localTools()->maskCurve()->isModified());
    QCOMPARE(ctrl->localTools()->maskCurve()->selectedPoint(), 1);
    QVERIFY(std::abs(ctrl->localTools()->maskCurve()->selectedOutputByte() - 191) <= 2);

    ctrl->undo();
    QCoreApplication::processEvents();
    QVERIFY(!ctrl->localTools()->maskCurve()->isModified());

    window->close();
    SharedEditStore::releaseForDataDir(dataDir);
}

void ToneCurvePanelTests::testCallbackNonReentrancySwitchRoutingAndParametricMenuReset() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString photoA = createGradientFixture(QDir(tempDir.path()), QStringLiteral("sw_a.png"));
    const QString photoB = createGradientFixture(QDir(tempDir.path()), QStringLiteral("sw_b.png"));
    const QString dataDir = tempDir.filePath(QStringLiteral("data"));

    QQmlApplicationEngine engine;
    engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
    QVERIFY(!engine.rootObjects().isEmpty());
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    QVERIFY(window != nullptr);
    window->resize(1400, 1280);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));

    auto* ctrl = window->property("controller").value<DevelopController*>();
    auto* dock = window->property("inspectorDock").value<QQuickItem*>();
    QVERIFY(ctrl != nullptr && dock != nullptr);
    ctrl->setDataDir(dataDir);
    ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
    ctrl->setPreviewLongEdge(240);
    ctrl->setAutoSaveTimerEnabled(false);
    ctrl->openFile(photoA);
    QVERIFY(waitSettled(*ctrl));
    dock->setProperty("activeGroup", QStringLiteral("light"));
    QTest::qWait(40);
    auto* canvas = findItem(dock, QStringLiteral("toneCurveCanvas"));
    QVERIFY(canvas != nullptr && canvas->property("configureSessionsCountForTest").isValid());

    auto dragNoReentrant = [](QQuickItem* c, double x0, double y0, double x1, double y1) {
        const int before = c->property("configureSessionsCountForTest").toInt();
        sendMouse(c, QEvent::MouseButtonPress, canvasNormToLocal(c, x0, y0), Qt::LeftButton, Qt::LeftButton);
        sendMouse(c, QEvent::MouseMove, canvasNormToLocal(c, 0.5 * (x0 + x1), 0.5 * (y0 + y1)), Qt::NoButton, Qt::LeftButton);
        sendMouse(c, QEvent::MouseMove, canvasNormToLocal(c, x1, y1), Qt::NoButton, Qt::LeftButton);
        sendMouse(c, QEvent::MouseButtonRelease, canvasNormToLocal(c, x1, y1), Qt::LeftButton, Qt::NoButton);
        QCOMPARE(c->property("reentrantConfigureCountForTest").toInt(), 0);
        QCOMPARE(c->property("configureSessionsCountForTest").toInt() - before, 1);
    };

    // 1. 点曲线拖动 + 换红通道标签后首次拖动 + 换参数曲线标签后首次拖动（均无回调重入）
    dragNoReentrant(canvas, 0.50, 0.50, 0.50, 0.70);
    const ToneCurveShape expectedMaster = ctrl->darkroomState().params.toneCurve.master;
    QCOMPARE(expectedMaster.points.size(), size_t{3});
    ctrl->curveUi()->selectTab(2);  // 红通道
    dragNoReentrant(canvas, 0.50, 0.50, 0.50, 0.32);
    const ToneCurveShape expectedRed = ctrl->darkroomState().params.toneCurve.red;
    QCOMPARE(expectedRed.points.size(), size_t{3});
    QCOMPARE(ctrl->darkroomState().params.toneCurve.master, expectedMaster);

    ctrl->curveUi()->selectTab(0);  // 参数曲线
    dragNoReentrant(canvas, 0.35, 0.50, 0.35, 0.41);
    dragNoReentrant(canvas, 0.25, 0.01, 0.20, 0.01);
    QVERIFY(!ctrl->darkroomState().params.toneCurve.parametric.isDefault());

    // 2. 参数曲线右键菜单“全部重置”只重置参数曲线，保留白点曲线与红通道
    const QPointF centerPx = canvasNormToLocal(canvas, 0.50, 0.50);
    sendMouse(canvas, QEvent::MouseButtonPress, centerPx, Qt::RightButton, Qt::RightButton);
    sendMouse(canvas, QEvent::MouseButtonRelease, centerPx, Qt::RightButton, Qt::NoButton);
    auto* resetParamAll = window->findChild<QObject*>(QStringLiteral("curveMenuResetParametricAll"));
    auto* resetAllCurves = window->findChild<QObject*>(QStringLiteral("curveMenuResetAllCurves"));
    QVERIFY(resetParamAll != nullptr && resetAllCurves != nullptr);
    QVERIFY(resetParamAll->property("enabled").toBool());
    QMetaObject::invokeMethod(resetParamAll, "triggered");
    QCoreApplication::processEvents();
    QVERIFY(ctrl->darkroomState().params.toneCurve.parametric.isDefault());
    QCOMPARE(ctrl->darkroomState().params.toneCurve.master, expectedMaster);
    QCOMPARE(ctrl->darkroomState().params.toneCurve.red, expectedRed);
    QVERIFY(!resetParamAll->property("enabled").toBool());
    QVERIFY(resetAllCurves->property("enabled").toBool());
    if (auto* menu = window->findChild<QObject*>(QStringLiteral("toneCurveContextMenu"))) QMetaObject::invokeMethod(menu, "close");

    // 3. 换蒙版图层后的首次拖动落到目标图层且无回调重入
    dock->setProperty("activeGroup", QStringLiteral("masks"));
    QTest::qWait(40);
    QCOMPARE(ctrl->localTools()->addLayerWithComponent(0), 0);
    QCOMPARE(ctrl->localTools()->addLayerWithComponent(1), 1);
    ctrl->localTools()->setSelectedLayerIndex(0);
    QTest::qWait(20);
    auto* localCanvas = findItem(dock, QStringLiteral("localToneCurveCanvas"));
    QVERIFY(localCanvas != nullptr);
    dragNoReentrant(localCanvas, 0.50, 0.50, 0.50, 0.74);
    QCOMPARE(ctrl->localTools()->maskStack().layers[0].adjustments.toneCurve.points.size(), size_t{3});
    QVERIFY(ctrl->localTools()->maskStack().layers[1].adjustments.toneCurve.isDefault());
    ctrl->localTools()->setSelectedLayerIndex(1);
    QTest::qWait(20);
    dragNoReentrant(localCanvas, 0.50, 0.50, 0.50, 0.28);
    QVERIFY(std::abs(ctrl->localTools()->maskStack().layers[1].adjustments.toneCurve.points[1].y - 0.28) < 0.03);
    QVERIFY(std::abs(ctrl->localTools()->maskStack().layers[0].adjustments.toneCurve.points[1].y - 0.74) < 0.03);

    // 4. 换照片后的首次拖动落到新照片且无回调重入
    dock->setProperty("activeGroup", QStringLiteral("light"));
    ctrl->openFile(photoB);
    QVERIFY(waitSettled(*ctrl));
    dragNoReentrant(canvas, 0.50, 0.50, 0.50, 0.64);
    QCOMPARE(ctrl->darkroomState().params.toneCurve.master.points.size(), size_t{3});
    ctrl->openFile(photoA);
    QVERIFY(waitSettled(*ctrl));
    QCOMPARE(ctrl->darkroomState().params.toneCurve.master, expectedMaster);
    QCOMPARE(ctrl->darkroomState().params.toneCurve.red, expectedRed);

    window->close();
    SharedEditStore::releaseForDataDir(dataDir);
}

void ToneCurvePanelTests::testCurveRenderingByteParity() {
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString photoPath = createGradientFixture(QDir(tempDir.path()), QStringLiteral("parity.png"));
    QVERIFY(!photoPath.isEmpty());

    // 通过新界面控制器操作与直接写入底层 DarkroomState 渲染出的像素须逐字节完全一致
    const QString dataA = tempDir.filePath(QStringLiteral("dataA"));
    const QString dataB = tempDir.filePath(QStringLiteral("dataB"));

    DevelopController ctrlUi;
    ctrlUi.setDataDir(dataA);
    ctrlUi.setGpuMode(SONY2FUJI_GPU_OFF);
    ctrlUi.setAutoSaveTimerEnabled(false);
    ctrlUi.openFile(photoPath);
    QVERIFY(waitSettled(ctrlUi));

    ctrlUi.curveUi()->applyPointPreset(1);  // 中对比度
    ctrlUi.setToneCurveApplyToLuminosity(true);
    ctrlUi.insertToneCurvePoint(1, 64.0 / 255.0, 52.0 / 255.0, false);  // 红通道
    ctrlUi.setParametricDarks(-22.0, false);
    ctrlUi.setParametricSplitShadow(0.22, false);
    ctrlUi.localTools()->addLayerWithComponent(static_cast<int>(MaskComponentKind::LinearGradient));
    ctrlUi.localTools()->insertLocalToneCurvePoint(0, 0.50, 0.68, false);
    QVERIFY(waitSettled(ctrlUi));
    const QImage uiImage = ctrlUi.latestFrame()->image;

    // 同一组曲线存入磁盘并在独立控制器重开渲染 -> 逐字节一致
    QVERIFY(ctrlUi.flushPendingSave());
    EditStoreBridge bridge;
    bridge.setDataDir(dataB);
    QVERIFY(bridge.savePhotoEdit(photoPath, ctrlUi.darkroomState(), true));

    DevelopController ctrlReloaded;
    ctrlReloaded.setDataDir(dataB);
    ctrlReloaded.setGpuMode(SONY2FUJI_GPU_OFF);
    ctrlReloaded.setAutoSaveTimerEnabled(false);
    ctrlReloaded.openFile(photoPath);
    QVERIFY(waitSettled(ctrlReloaded));
    QVERIFY(imagesByteIdentical(uiImage, ctrlReloaded.latestFrame()->image));

    SharedEditStore::releaseForDataDir(dataA);
    SharedEditStore::releaseForDataDir(dataB);
}

void ToneCurvePanelTests::testNarrow280pxSixLocalesNoTruncation_data() {
    QTest::addColumn<QString>("locale");
    QTest::newRow("zh-Hans") << QStringLiteral("zh_CN");
    QTest::newRow("en") << QStringLiteral("en_US");
    QTest::newRow("de") << QStringLiteral("de_DE");
    QTest::newRow("fr") << QStringLiteral("fr_FR");
    QTest::newRow("ja") << QStringLiteral("ja_JP");
    QTest::newRow("es") << QStringLiteral("es_ES");
}

void ToneCurvePanelTests::testNarrow280pxSixLocalesNoTruncation() {
    QFETCH(QString, locale);
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString photoPath = createGradientFixture(QDir(tempDir.path()), QStringLiteral("narrow.png"));
    QVERIFY(!photoPath.isEmpty());
    const QString dataDir = tempDir.filePath(QStringLiteral("data"));

    QLocale::setDefault(QLocale(locale));
    QQmlApplicationEngine engine;
    engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
    QVERIFY(!engine.rootObjects().isEmpty());
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    QVERIFY(window != nullptr);
    window->resize(1280, 900);
    window->setProperty("inspectorWidth", 280);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window, 5000));

    auto* ctrl = window->property("controller").value<DevelopController*>();
    auto* dock = window->property("inspectorDock").value<QQuickItem*>();
    QVERIFY(ctrl != nullptr && dock != nullptr);
    ctrl->setDataDir(dataDir);
    ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
    ctrl->setPreviewLongEdge(240);
    ctrl->setAutoSaveTimerEnabled(false);
    ctrl->openFile(photoPath);
    QVERIFY(waitSettled(*ctrl));

    // 1. 点曲线页（测“中对比度”和“自定义”两种最长德文下拉文本与顶栏居中）
    dock->setProperty("activeGroup", QStringLiteral("light"));
    ctrl->curveUi()->selectTab(1);
    ctrl->curveUi()->applyPointPreset(1);  // Mittlerer Kontrast
    QTest::qWait(40);
    auto* card = findItem(dock, QStringLiteral("toneCurveCard"));
    auto* canvas = findItem(dock, QStringLiteral("toneCurveCanvas"));
    QVERIFY(card && canvas);
    verifyIconsRowCentered(dock, QStringLiteral("narrow280[%1]").arg(locale));
    QVERIFY(std::abs(canvas->width() - canvas->height()) < 1.0);
    verifyNoOverflowOrTruncation(dock, card, locale, QStringLiteral("PointCurve_Medium"));

    ctrl->insertToneCurvePoint(0, 0.35, 0.42, false);  // Benutzerdefiniert
    QTest::qWait(30);
    verifyNoOverflowOrTruncation(dock, card, locale, QStringLiteral("PointCurve_Custom"));

    // 2. 参数曲线页
    ctrl->curveUi()->selectTab(0);
    ctrl->curveUi()->setActiveBandFromCanvas(1);  // Dunkle Mitteltöne
    QTest::qWait(40);
    verifyNoOverflowOrTruncation(dock, card, locale, QStringLiteral("ParametricCurve"));

    // 3. 局部蒙版曲线
    dock->setProperty("activeGroup", QStringLiteral("masks"));
    ctrl->localTools()->addLayerWithComponent(0);
    QTest::qWait(40);
    auto* localSection = findItem(dock, QStringLiteral("localToneCurveSection"));
    verifyNoOverflowOrTruncation(dock, localSection, locale, QStringLiteral("LocalMaskCurve"));

    window->close();
    SharedEditStore::releaseForDataDir(dataDir);
}

QTEST_MAIN(ToneCurvePanelTests)
#include "tone_curve_panel_tests.moc"
