#include "subject_test_support.h"

#include "Bridge/LocalTools/LocalMaskBrushTarget.h"

#include <QFile>

#include <cmath>

using namespace rawlab;
using namespace subject_test;

namespace {

MaskBooleanOp opFrom(const QString& name) {
    return name == QStringLiteral("subtract") ? MaskBooleanOp::Subtract : MaskBooleanOp::Add;
}

std::vector<MaskPoint> points(int count) {
    std::vector<MaskPoint> out;
    for (int i = 0; i < count; ++i) out.push_back({static_cast<float>(i) / static_cast<float>(std::max(1, count)), 0.5f});
    return out;
}

// 固定数据里的画笔写法：[笔数, 点数]，点数为负表示在这个画笔里擦掉。
MaskComponentState brushFrom(const QJsonObject& json) {
    MaskComponentState brush;
    brush.kind = MaskComponentKind::Brush;
    brush.op = opFrom(json.value(QStringLiteral("op")).toString());
    brush.enabled = json.value(QStringLiteral("enabled")).toBool(true);
    brush.inverted = json.value(QStringLiteral("inverted")).toBool(false);
    brush.opacity = static_cast<float>(json.value(QStringLiteral("opacity")).toDouble(100.0));
    for (const QJsonValue& group : json.value(QStringLiteral("strokes")).toArray()) {
        const int signedPoints = group.toArray().at(1).toInt();
        BrushStrokeParams stroke;
        stroke.points = points(std::abs(signedPoints));
        stroke.erase = signedPoints < 0;
        for (int i = 0; i < group.toArray().at(0).toInt(); ++i) brush.brush.strokes.push_back(stroke);
    }
    return brush;
}

QJsonObject describe(const MaskComponentState& component) {
    QJsonArray strokes;
    for (const BrushStrokeParams& stroke : component.brush.strokes) {
        const int count = static_cast<int>(stroke.points.size()) * (stroke.erase ? -1 : 1);
        QJsonArray last = strokes.isEmpty() ? QJsonArray() : strokes.last().toArray();
        if (!last.isEmpty() && last.at(1).toInt() == count) {
            last[0] = last.at(0).toInt() + 1;
            strokes[strokes.size() - 1] = last;
        } else {
            strokes.append(QJsonArray{1, count});
        }
    }
    QJsonObject out{{QStringLiteral("op"), component.op == MaskBooleanOp::Subtract ? QStringLiteral("subtract") : QStringLiteral("add")},
                    {QStringLiteral("strokes"), strokes}};
    if (!component.enabled) out.insert(QStringLiteral("enabled"), false);
    if (component.inverted) out.insert(QStringLiteral("inverted"), true);
    if (component.opacity != 100.0f) out.insert(QStringLiteral("opacity"), static_cast<double>(component.opacity));
    return out;
}

QByteArray jsonText(const QJsonArray& value) { return QJsonDocument(value).toJson(QJsonDocument::Compact); }

}  // namespace

class ImageMaskBrushTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QVERIFY(cache_.isValid());
        qputenv("XDG_CACHE_HOME", cache_.path().toUtf8());
    }

    // 与 Mac、iPhone、安卓、Windows 重放同一份笔画，结果必须相同。
    void strokesFollowTheSharedRules_data() {
        QTest::addColumn<QJsonObject>("scenario");
        QFile file(QStringLiteral(RAWLAB_SOURCE_ROOT "/Shared/fixtures/image-mask-strokes-v1.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonArray cases = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("cases")).toArray();
        QVERIFY(cases.size() >= 10);
        for (const QJsonValue& value : cases) {
            QTest::newRow(qPrintable(value.toObject().value(QStringLiteral("id")).toString())) << value.toObject();
        }
    }
    void strokesFollowTheSharedRules() {
        QFETCH(QJsonObject, scenario);
        LocalMaskLayerState layer;
        layer.inverted = scenario.value(QStringLiteral("inverted")).toBool();
        MaskComponentState image;
        image.kind = MaskComponentKind::Raster;
        image.raster = subjectMask();
        layer.components.push_back(image);
        for (const QJsonValue& brush : scenario.value(QStringLiteral("brushes")).toArray()) layer.components.push_back(brushFrom(brush.toObject()));

        int added = 0;
        for (const QJsonValue& value : scenario.value(QStringLiteral("steps")).toArray()) {
            const QJsonObject step = value.toObject();
            LocalMaskStackState stack;
            stack.layers.push_back(layer);
            BrushStrokeParams stroke;
            stroke.erase = step.value(QStringLiteral("erase")).toBool();
            stroke.points = points(step.value(QStringLiteral("points")).toInt());
            const auto painted = paintOnImageMask(layer, stack.totalBrushPoints(), stroke, "new" + std::to_string(++added));
            const bool full = step.value(QStringLiteral("full")).toBool();
            QCOMPARE(imageMaskBrushIsFull(stack, 0u, stroke.erase), full);
            QCOMPARE(painted.has_value(), !full);
            if (full) continue;
            layer = *painted;
            QVERIFY(layer.components[0].raster == image.raster);
            QJsonArray actual;
            for (size_t i = 1u; i < layer.components.size(); ++i) actual.append(describe(layer.components[i]));
            QCOMPARE(jsonText(actual), jsonText(step.value(QStringLiteral("brushes")).toArray()));
        }
    }

    // 真实鼠标在照片上擦掉一块、再涂回来：识别出的数据不变，每一笔一步撤销，照片也跟着变。
    void mouseStrokesRubOutAndPaintBack() {
        SubjectWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.lt->addSubjectLayer(subjectMask()));
        w.lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 2.0, false);
        QVERIFY(waitForPhoto(*w.ctrl));
        const auto detected = w.layers()[0].components[0].raster;
        const double plain = brightness(w, {0.1, 0.5});
        const double lifted = brightness(w, {0.5, 0.5});
        QVERIFY(lifted > plain + 60.0);

        QVERIFY(w.visible("imageMaskSection"));
        w.lt->setBrushRadius(0.08);
        w.lt->setBrushFeather(0.0);
        const int steps = w.ctrl->undoCount();
        QVERIFY(w.click("brushEraseModeButton"));
        stroke(w, {0.4, 0.5}, {0.6, 0.5});
        QCOMPARE(w.layers()[0].components.size(), size_t{2});
        QCOMPARE(w.layers()[0].components[1].op, MaskBooleanOp::Subtract);
        QCOMPARE(w.layers()[0].components[1].brush.strokes.size(), size_t{1});
        QVERIFY(w.layers()[0].components[1].brush.strokes[0].points.size() >= 4u);
        QVERIFY(w.layers()[0].components[0].raster->json == detected->json);
        QCOMPARE(w.lt->selectedComponentIndex(), 0);  // 还能接着涂
        QCOMPARE(w.ctrl->undoCount(), steps + 1);
        const double rubbed = brightness(w, {0.5, 0.5});
        QVERIFY2(rubbed < lifted - 60.0, qPrintable(QString::number(rubbed)));
        QTRY_COMPARE(w.stored().layers.size(), size_t{1});
        QTRY_COMPARE(w.stored().layers[0].components.size(), size_t{2});

        QVERIFY(w.click("brushPaintModeButton"));
        stroke(w, {0.4, 0.5}, {0.6, 0.5});
        QCOMPARE(w.layers()[0].components.size(), size_t{3});
        QVERIFY(brightness(w, {0.5, 0.5}) > lifted - 5.0);
        stroke(w, {0.05, 0.9}, {0.2, 0.9});  // 主体外面也能加
        QVERIFY(brightness(w, {0.12, 0.9}) > plain + 60.0);
        QCOMPARE(w.ctrl->undoCount(), steps + 3);
        w.ctrl->undo();
        w.ctrl->undo();
        w.ctrl->undo();
        QCOMPARE(w.layers()[0].components.size(), size_t{1});
        QVERIFY(std::abs(brightness(w, {0.5, 0.5}) - lifted) < 1.0);
        QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
    }

    void escapeTakesBackTheStroke() {
        SubjectWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.lt->addSubjectLayer(subjectMask()));
        QVERIFY(waitForPhoto(*w.ctrl));
        const auto before = w.lt->maskStack();
        const int steps = w.ctrl->undoCount();
        w.press({0.4, 0.5});
        w.move({0.4, 0.5}, {0.6, 0.5});
        QCOMPARE(w.layers()[0].components.size(), size_t{2});
        QTest::keyClick(w.window, Qt::Key_Escape);
        QVERIFY(w.lt->maskStack() == before);
        w.move({0.6, 0.5}, {0.6, 0.7});
        w.release({0.6, 0.7});
        QVERIFY(w.lt->maskStack() == before);
        QCOMPARE(w.ctrl->undoCount(), steps);
    }

    // 一笔画得再长也只有一个画笔组件，抽稀后首尾两点还在原处。
    void longStrokeStaysOneStroke() {
        QTemporaryDir tmp;
        DevelopController ctrl;
        openWithSubject(ctrl, tmp);
        auto* lt = ctrl.localTools();
        lt->setBrushRadius(0.0005);
        lt->beginBrushStroke(0.01, 0.01);
        for (int i = 1; i <= 2600; ++i) lt->appendBrushPoint(0.01 + 0.0016 * (i % 600), 0.01 + 0.0016 * (i / 600 + i % 2));
        lt->appendBrushPoint(0.99, 0.99);
        lt->endBrushStroke();
        const auto& components = lt->maskStack().layers[0].components;
        QCOMPARE(components.size(), size_t{2});
        QCOMPARE(components[1].brush.strokes.size(), size_t{1});
        const auto& written = components[1].brush.strokes[0].points;
        QCOMPARE(written.size(), kLocalMaskMaxPointsPerStroke);
        QCOMPARE(written.front(), (MaskPoint{0.01f, 0.01f}));
        QCOMPARE(written.back(), (MaskPoint{0.99f, 0.99f}));
        QCOMPARE(ctrl.undoCount(), 2);
    }

    void fullBrushChangesNothingAndSaysSo() {
        QTemporaryDir tmp;
        DevelopController ctrl;
        openWithSubject(ctrl, tmp);
        auto* lt = ctrl.localTools();
        QVERIFY(!lt->imageMaskBrushFull());
        for (int i = 0; i < 15; ++i) (void)lt->addComponentToSelectedLayer(0);
        QVERIFY(!lt->imageMaskBrushFull());  // 选中的不是图像蒙版
        lt->setSelectedComponentIndex(0);
        QVERIFY(lt->imageMaskBrushFull());
        const auto before = lt->maskStack();
        const int steps = ctrl.undoCount();
        lt->beginBrushStroke(0.5, 0.5);
        lt->appendBrushPoint(0.7, 0.7);
        lt->endBrushStroke();
        QVERIFY(lt->maskStack() == before);
        QCOMPARE(ctrl.undoCount(), steps);
    }

    void featherChangesOnlyTheEdge() {
        QTemporaryDir tmp;
        DevelopController ctrl;
        openWithSubject(ctrl, tmp);
        auto* lt = ctrl.localTools();
        const QJsonObject before = lt->maskStack().layers[0].components[0].raster->json;
        lt->setImageMaskFeather(0, 0, 12.0, true);
        lt->setImageMaskFeather(0, 0, 30.0, true);
        lt->setImageMaskFeather(0, 0, 30.0, false);
        QCOMPARE(ctrl.undoCount(), 2);
        QCOMPARE(lt->selectedComponent().value(QStringLiteral("rasterFeather")).toDouble(), 30.0);
        QJsonObject after = lt->maskStack().layers[0].components[0].raster->json;
        QCOMPARE(after.value(QStringLiteral("feather")).toDouble(), 30.0);
        after.remove(QStringLiteral("feather"));
        QVERIFY(after == before);
        QVERIFY(lt->maskStack().rastersValid());
        lt->setImageMaskFeather(0, 0, 0.0, false);
        QVERIFY(lt->maskStack().layers[0].components[0].raster->json == before);
        lt->setImageMaskFeather(0, 0, 400.0, false);
        QCOMPARE(lt->maskStack().layers[0].components[0].raster->feather(), 100.0);
    }

    void layerThatIsOffSaysSo() {
        SubjectWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.lt->addSubjectLayer(subjectMask()));
        QVERIFY(!w.visible("maskLayerOffNotice"));
        w.lt->setLayerEnabled(0, false);
        QTRY_VERIFY(w.visible("maskLayerOffNotice"));
        QVERIFY(w.click("maskLayerTurnOnButton"));
        QVERIFY(w.layers()[0].enabled);
        QTRY_VERIFY(!w.visible("maskLayerOffNotice"));

        // 组件列表里的开关只停用这一个组件。
        QVERIFY(w.click("maskCompEnable_0"));
        QTRY_VERIFY(!w.layers()[0].components[0].enabled);
        QVERIFY(w.layers()[0].enabled);
        QVERIFY(w.click("maskCompEnable_0"));
        QTRY_VERIFY(w.layers()[0].components[0].enabled);
    }

    // 橡皮的说明要看所选图层里有没有图像蒙版；最后一个图层没了也不能报错。
    void lastLayerGoesAwayWithTheEraserSelected() {
        SubjectWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.lt->addSubjectLayer(subjectMask()));
        (void)w.lt->addComponentToSelectedLayer(static_cast<int>(MaskComponentKind::Brush));
        w.lt->setBrushErase(true);
        QVERIFY(w.visible("brushEraseHint"));
        w.lt->removeLayer(0);
        QVERIFY(w.layers().empty());
        w.ctrl->undo();
        w.lt->setSelectedComponentIndex(1);
        QVERIFY(w.visible("brushEraseHint"));
        w.ctrl->redo();
        QVERIFY(w.layers().empty());
        w.lt->addLayerWithComponent(static_cast<int>(MaskComponentKind::Brush));
        QVERIFY(w.item("brushEraseModeButton")->isVisible() && !w.visible("brushEraseHint"));
        w.ctrl->undo();
        QVERIFY(w.layers().empty());
        QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
    }

    // 隐藏洋红区域只影响显示；换一张照片后又会显示，免得选完主体什么也看不到。
    void hidingTheAreaLastsForThePhoto() {
        SubjectWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.lt->addSubjectLayer(subjectMask()));
        QVERIFY(waitForPhoto(*w.ctrl));
        const int steps = w.ctrl->undoCount();
        w.lt->toggleMaskOverlay();
        QVERIFY(!w.lt->showMaskOverlay());
        QVERIFY(w.layers()[0].enabled);
        QCOMPARE(w.ctrl->undoCount(), steps);
        w.ctrl->openFile(createPhoto(w.tmp.filePath(QStringLiteral("other.png"))));
        QVERIFY(waitForPhoto(*w.ctrl));
        QVERIFY(w.lt->showMaskOverlay());
    }

private:
    static void openWithSubject(DevelopController& ctrl, const QTemporaryDir& tmp) {
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        ctrl.setPreviewLongEdge(256);
        ctrl.openFile(createPhoto(tmp.filePath(QStringLiteral("photo.png"))));
        QVERIFY(waitForPhoto(ctrl));
        QVERIFY(ctrl.localTools()->addSubjectLayer(subjectMask()));
        QCOMPARE(ctrl.undoCount(), 1);
    }
    static void stroke(const SubjectWindow& w, const QPointF& from, const QPointF& to) {
        w.press(from);
        w.move(from, to);
        w.release(to);
        QVERIFY(waitForPhoto(*w.ctrl));
    }
    static double brightness(const SubjectWindow& w, const QPointF& norm) {
        const QImage image = w.ctrl->latestFrame()->image;
        return qGray(image.pixel(static_cast<int>(norm.x() * image.width()), static_cast<int>(norm.y() * image.height())));
    }

    QTemporaryDir cache_;
};

QTEST_MAIN(ImageMaskBrushTests)
#include "image_mask_brush_tests.moc"
