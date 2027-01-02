#include "../agent/agent_rpc_client.h"
#include "subject_test_support.h"

#include <QAccessible>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QLocale>
#include <QQmlExtensionPlugin>
#include <QQuickStyle>
#include <QSignalSpy>

#include <algorithm>
#include <cmath>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

using namespace subject_test;
using namespace rawlab;

namespace {

bool imagesEqual(const QImage& a, const QImage& b) {
    if (a.isNull() || b.isNull() || a.size() != b.size()) return false;
    const QImage ra = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage rb = b.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < ra.height(); ++y) {
        if (std::memcmp(ra.constScanLine(y), rb.constScanLine(y), static_cast<size_t>(ra.width()) * 4u) != 0) {
            return false;
        }
    }
    return true;
}

QByteArray readAllBytes(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

void collectVisibleTexts(QQuickItem* item, QList<QQuickItem*>& out) {
    if (!item || !item->isVisible()) return;
    if (item->property("text").typeId() == QMetaType::QString && !item->property("text").toString().isEmpty()) {
        out.append(item);
    }
    for (QQuickItem* child : item->childItems()) collectVisibleTexts(child, out);
}

bool containsHan(const QString& text) {
    return std::any_of(text.begin(), text.end(), [](QChar ch) {
        return ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF;
    });
}

void verifyItemReadable(QQuickItem* area, const QString& lang) {
    QList<QQuickItem*> texts;
    collectVisibleTexts(area, texts);
    QVERIFY(!texts.isEmpty());
    for (const QQuickItem* ti : texts) {
        const QString s = ti->property("text").toString();
        const QByteArray where = s.toUtf8();
        QVERIFY2(lang == QStringLiteral("zh") || lang == QStringLiteral("ja") || !containsHan(s), where.constData());
        QVERIFY2(!s.contains(QStringLiteral("{0}")) && !s.contains(QStringLiteral("{1}")), where.constData());
        QVERIFY2(!ti->property("truncated").toBool(), where.constData());
        const qreal left = ti->mapToItem(area, QPointF(0, 0)).x();
        QVERIFY2(left >= -1.0 && left + ti->width() <= area->width() + 1.0, where.constData());
    }
}

void saveInspectorShot(QQuickWindow* window, const QString& outPath) {
    QTest::qWait(150);
    auto* dock = window->property("inspectorDock").value<QQuickItem*>();
    QVERIFY(dock != nullptr);
    const QImage full = window->grabWindow();
    QVERIFY(!full.isNull());
    const qreal dpr = window->devicePixelRatio();
    const QPointF tl = dock->mapToScene(QPointF(0, 0));
    const int x = std::max(0, static_cast<int>(std::floor((tl.x() - 24.0) * dpr)));
    const int y = std::max(0, static_cast<int>(std::floor(tl.y() * dpr)));
    const int w = std::min(full.width() - x, static_cast<int>(std::ceil((dock->width() + 24.0) * dpr)));
    const int h = std::min(full.height() - y, static_cast<int>(std::ceil(std::min(dock->height(), 760.0) * dpr)));
    QVERIFY(w > 0 && h > 0);
    QVERIFY(full.copy(x, y, w, h).save(outPath));
}

}  // namespace

class MaskLayersTests final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
        shotsDir_ = qEnvironmentVariable("RAWLAB_MASK_LAYERS_SHOTS_DIR");
        QVERIFY(cache_.isValid());
        qputenv("XDG_CACHE_HOME", cache_.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", cache_.path().toUtf8());
    }

    void init() {
        QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
    }

    void selectBackgroundMatchesSubjectInvertedAndWorksEverywhere() {
        SubjectWindow w;
        QVERIFY(w.ready);
        w.ctrl->setAutoSaveTimerEnabled(false);

        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.layers().size(), size_t{1});
        QVERIFY(w.click("selectBackgroundButton"));
        QTRY_COMPARE(w.layers().size(), size_t{2});

        const auto& subj = w.layers()[0];
        const auto& bg = w.layers()[1];
        QCOMPARE(QString::fromStdString(subj.name), QStringLiteral("主体"));
        QCOMPARE(QString::fromStdString(bg.name), QStringLiteral("背景"));
        QVERIFY(!subj.inverted);
        QVERIFY(bg.inverted);
        QVERIFY(bg.enabled);
        QCOMPARE(bg.amount, 100.0f);
        QVERIFY(bg.adjustments.isDefault());
        QCOMPARE(bg.components.size(), size_t{1});
        QCOMPARE(bg.components[0].raster->json, subj.components[0].raster->json);
        QCOMPARE(w.ctrl->undoCount(), 2);

        // 一步撤销与重做
        w.ctrl->undo();
        QCOMPARE(w.layers().size(), size_t{1});
        w.ctrl->redo();
        QCOMPARE(w.layers().size(), size_t{2});
        QVERIFY(w.layers()[1].inverted);

        // 1. 洋红叠加：等新异步叠加帧到达，反转的背景图层在四角应有洋红像素、中心透明
        QTRY_VERIFY_WITH_TIMEOUT(
            !w.lt->maskOverlayImage().isNull() && w.lt->maskOverlayImage().pixelColor(2, 2).alpha() > 10,
            10000);
        const QImage ov = w.lt->maskOverlayImage();
        QCOMPARE(ov.pixelColor(ov.width() / 2, ov.height() / 2).alpha(), 0);

        // 2. 边缘羽化
        w.lt->setImageMaskFeather(1, 0, 40.0, false);
        QCOMPARE(w.layers()[1].components[0].raster->feather(), 40.0);
        QVERIFY(w.layers()[1].inverted);

        // 3. 涂抹与擦除（在反转图层上画和擦都产生对应的画笔组件）
        w.lt->setBrushErase(false);
        w.press({0.1, 0.1});
        w.move({0.1, 0.1}, {0.2, 0.1});
        w.release({0.2, 0.1});
        QCOMPARE(w.layers()[1].components.size(), size_t{2});
        w.lt->setBrushErase(true);
        w.press({0.8, 0.8});
        w.move({0.8, 0.8}, {0.9, 0.8});
        w.release({0.9, 0.8});
        QCOMPARE(w.layers()[1].components.size(), size_t{3});

        // 4. 导出反转图层
        w.lt->setLocalAdjustment(1, QStringLiteral("exposureEv"), 1.0, false);
        QVERIFY(waitForPhoto(*w.ctrl));
        const QString outJpg = w.tmp.filePath(QStringLiteral("bg_export.jpg"));
        QSignalSpy expSpy(w.ctrl, &DevelopController::exportFinished);
        w.ctrl->startExport(outJpg, 0, 0, 90, 0, 0, 0, false, false);
        QTRY_COMPARE_WITH_TIMEOUT(expSpy.size(), 1, 15000);
        QVERIFY(expSpy.first().at(0).toBool());
        QVERIFY(QFileInfo(outJpg).size() > 100);

        // 5. 镜头设置变化后的“已过时”提示（在 RAW 照片上验证）
        w.ctrl->openFile(fixtureDngPath());
        QVERIFY(waitForPhoto(*w.ctrl));
        QTRY_VERIFY(w.subject().canSelect());
        QVERIFY(w.click("selectBackgroundButton"));
        QTRY_COMPARE(w.layers().size(), size_t{1});
        QVERIFY(w.layers()[0].inverted);
        w.ctrl->setLensDistortion(!w.ctrl->darkroomState().params.lensCorrection.distortion);
        QTRY_COMPARE(w.text("subjectNoticeText"), QStringLiteral("照片设置已变化，请重新选择主体。"));
    }

    void duplicateNameUtf8CjkAndEmojiTruncation() {
        QCOMPARE(duplicatedMaskLayerName("主体", "副本"), std::string("主体 副本"));
        QCOMPARE(duplicatedMaskLayerName("", "副本"), std::string("副本"));

        // 中文超长：保留“副本”，总字节 <= 128，UTF-8 合法且不拆断汉字
        const QString longZh = QString(60, QChar(0x6D4B));  // 180 UTF-8 bytes
        const std::string resZh = duplicatedMaskLayerName(longZh.toStdString(), "副本", kLocalMaskMaxNameBytes);
        QVERIFY(resZh.size() <= kLocalMaskMaxNameBytes);
        QVERIFY(QString::fromUtf8(resZh).endsWith(QStringLiteral(" 副本")));
        QCOMPARE(QString::fromUtf8(resZh).toUtf8().toStdString(), resZh);

        // 4 字节表情与 ZWJ 组合表情：截断原名保留后缀，不拆断组合字素簇
        const QString family = QString::fromUtf8("\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6");
        QString longEmoji;
        for (int i = 0; i < 10; ++i) longEmoji += family;  // 10 * 25 = 250 bytes
        const std::string resEmoji = duplicatedMaskLayerName(longEmoji.toStdString(), "副本", kLocalMaskMaxNameBytes);
        QVERIFY(resEmoji.size() <= kLocalMaskMaxNameBytes);
        const QString decoded = QString::fromUtf8(resEmoji);
        QVERIFY(decoded.endsWith(QStringLiteral(" 副本")));
        const QString basePart = decoded.left(decoded.size() - 3);
        QVERIFY(!basePart.isEmpty());
        QCOMPARE(basePart.size() % family.size(), 0);
    }

    void duplicateAndDuplicateInvertBehaviorLimitsAndBudgets() {
        SubjectWindow w;
        QVERIFY(w.ready);
        w.ctrl->setAutoSaveTimerEnabled(false);

        // 建两个图层：0 号有局部调整、数量 75、停用；1 号紧随其后
        QCOMPARE(w.lt->addLayerWithComponent(0), 0);
        w.lt->setLayerName(0, QStringLiteral("天空"));
        w.lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 1.2, false);
        w.lt->setLayerAmount(0, 75.0, false);
        w.lt->setLayerEnabled(0, false);
        QCOMPARE(w.lt->addLayerWithComponent(1), 1);
        w.lt->setLayerName(1, QStringLiteral("地面"));
        QVERIFY(waitForPhoto(*w.ctrl));
        const std::string id0 = w.layers()[0].id;
        const std::string comp0 = w.layers()[0].components[0].id;
        const std::string id1 = w.layers()[1].id;

        // 正在拖滑块时不响应
        w.ctrl->setExposureEv(0.4, true);
        QCOMPARE(w.lt->duplicateLayer(0, false), -1);
        QCOMPARE(w.layers().size(), size_t{2});
        w.ctrl->setExposureEv(0.4, false);

        // 复制图层 0：紧跟在位置 1，原图层 1 后移到位置 2，编号全部换新，属性全复制，且先存好未保存修改
        const int dupIdx = w.lt->duplicateLayer(0, false);
        QCOMPARE(dupIdx, 1);
        QCOMPARE(w.layers().size(), size_t{3});
        QCOMPARE(w.lt->selectedLayerIndex(), 1);
        QCOMPARE(w.layers()[2].id, id1);
        const auto& dup = w.layers()[1];
        QVERIFY(dup.id != id0);
        QVERIFY(dup.components[0].id != comp0);
        QCOMPARE(QString::fromStdString(dup.name), QStringLiteral("天空 副本"));
        QCOMPARE(dup.adjustments.exposureEv, 1.2f);
        QCOMPARE(dup.amount, 75.0f);
        QCOMPARE(dup.enabled, false);
        QCOMPARE(dup.inverted, false);
        QVERIFY(w.ctrl->undoActionText().contains(QStringLiteral("复制图层")));

        // 撤销/重做单步生效
        w.ctrl->undo();
        QCOMPARE(w.layers().size(), size_t{2});
        w.ctrl->redo();
        QCOMPARE(w.layers().size(), size_t{3});

        // 复制并反转：画面逐像素不变，局部调整清零、数量 100%、反转取反
        w.lt->setLayerEnabled(0, true);
        QVERIFY(waitForPhoto(*w.ctrl));
        const QImage beforeDupInv = w.ctrl->latestFrame()->resolveCpuImage();
        QVERIFY(!beforeDupInv.isNull());
        const int invIdx = w.lt->duplicateLayer(0, true);
        QCOMPARE(invIdx, 1);
        QVERIFY(waitForPhoto(*w.ctrl));
        const auto& invLayer = w.layers()[1];
        QVERIFY(invLayer.inverted);
        QVERIFY(invLayer.adjustments.isDefault());
        QCOMPARE(invLayer.amount, 100.0f);
        QVERIFY(w.ctrl->undoActionText().contains(QStringLiteral("复制并反转")));
        QVERIFY(imagesEqual(beforeDupInv, w.ctrl->latestFrame()->resolveCpuImage()));

        // 空名称图层复制时用“蒙版 N 副本”
        w.lt->setLayerName(0, QString());
        const int emptyNameDup = w.lt->duplicateLayer(0, false);
        QCOMPARE(emptyNameDup, 1);
        QCOMPARE(QString::fromStdString(w.layers()[1].name), QStringLiteral("蒙版 1 副本"));

        // 16 层上限
        while (w.lt->layerCount() < static_cast<int>(kLocalMaskMaxLayers)) {
            QVERIFY(w.lt->addLayerWithComponent(0) >= 0);
        }
        QVERIFY(!w.lt->canDuplicateLayer());
        QCOMPARE(w.lt->duplicateLayer(0, false), -1);
        QCOMPARE(w.lt->duplicateLayer(0, true), -1);

        // 图像蒙版额度放不下时不写入并给出说明
        w.lt->clearAllLocalMasks();
        const auto largeRaster = subjectMask(2048, 2048);
        while (w.lt->addSubjectLayer(largeRaster)) {}
        const int countBeforeRaster = w.lt->layerCount();
        const int undoBeforeRaster = w.ctrl->undoCount();
        QCOMPARE(w.lt->duplicateLayer(0, false), -1);
        QCOMPARE(w.lt->layerCount(), countBeforeRaster);
        QCOMPARE(w.ctrl->undoCount(), undoBeforeRaster);
        QTRY_COMPARE(w.text("subjectNoticeText"), QStringLiteral("蒙版数据已达上限，请先删除不用的蒙版。"));

        // 画笔点数放不下时不写入并给出说明：构造含 17000 个点的图层，复制会超 32768 上限
        LocalMaskStackState brushStack{};
        LocalMaskLayerState brushLayer{};
        brushLayer.id = generateLocalEditId("mask");
        brushLayer.name = "画笔满额";
        MaskComponentState brushComp{};
        brushComp.id = generateLocalEditId("comp");
        brushComp.kind = MaskComponentKind::Brush;
        for (int s = 0; s < 34; ++s) {
            BrushStrokeParams stroke{};
            stroke.points.reserve(500);
            for (int p = 0; p < 500; ++p) {
                stroke.points.push_back(MaskPoint{0.1f + (p % 25) * 0.03f, 0.1f + (p / 25) * 0.03f});
            }
            brushComp.brush.strokes.push_back(std::move(stroke));
        }
        brushLayer.components.push_back(std::move(brushComp));
        brushStack.layers.push_back(std::move(brushLayer));
        QCOMPARE(brushStack.totalBrushPoints(), size_t{17000});
        LocalMaskStackState dummyOut{};
        size_t dummyIdx = 0u;
        QCOMPARE(brushStack.duplicateLayer(0, false, "副本", "蒙版 1", dummyOut, dummyIdx),
                 MaskDuplicateFailure::StackBudgetExceeded);

        // 写进编辑库再由控制器打开，验证真实控制器的画笔点数超额拒绝与提示
        const QString brushPhoto = createPhoto(w.tmp.filePath(QStringLiteral("brush_full.png")));
        DarkroomState brushState{};
        brushState.params.rasterInput = true;
        brushState.params.localMasks = brushStack;
        EditStoreBridge store;
        store.setDataDir(w.ctrl->dataDir());
        QVERIFY(store.savePhotoEdit(brushPhoto, brushState, true));
        w.ctrl->openFile(brushPhoto);
        QVERIFY(waitForPhoto(*w.ctrl));
        QCOMPARE(w.lt->layerCount(), 1);
        QCOMPARE(w.lt->maskStack().totalBrushPoints(), size_t{17000});
        const int undoBeforeBrush = w.ctrl->undoCount();
        QCOMPARE(w.lt->duplicateLayer(0, false), -1);
        QCOMPARE(w.lt->layerCount(), 1);
        QCOMPARE(w.ctrl->undoCount(), undoBeforeBrush);
        QTRY_COMPARE(w.text("subjectNoticeText"), QStringLiteral("蒙版数据已达上限，请先删除不用的蒙版。"));
    }

    void isolateLayerPixelsDetailRoiDisabledSliderAndByteIdenticalExport() {
        SubjectWindow w;
        QVERIFY(w.ready);
        w.ctrl->setAutoSaveTimerEnabled(false);

        // 图层 0（启用，上半大幅提亮）；图层 1（停用，下半大幅压暗）
        QCOMPARE(w.lt->addLayerWithComponent(0), 0);
        w.lt->setLayerName(0, QStringLiteral("上半"));
        w.lt->setLinearParams(0, 0, 0.5, 0.1, 0.5, 0.4, 20.0, false);
        w.lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 2.0, false);

        QCOMPARE(w.lt->addLayerWithComponent(0), 1);
        w.lt->setLayerName(1, QStringLiteral("下半"));
        w.lt->setLinearParams(1, 0, 0.5, 0.9, 0.5, 0.6, 20.0, false);
        w.lt->setLocalAdjustment(1, QStringLiteral("exposureEv"), -2.0, false);
        w.lt->setLayerEnabled(1, true);
        QVERIFY(waitForPhoto(*w.ctrl));
        const QImage fullTwoEnabled = w.ctrl->latestFrame()->resolveCpuImage();

        // 先测参考画面：只有图层 0 生效（此时把图层 1 停用再渲染一份参考图）
        w.lt->setLayerEnabled(1, false);
        QVERIFY(waitForPhoto(*w.ctrl));
        const QImage onlyLayer0Ref = w.ctrl->latestFrame()->resolveCpuImage();
        QVERIFY(!imagesEqual(fullTwoEnabled, onlyLayer0Ref));

        // 恢复两层启用，导出一份正常导出图
        w.lt->setLayerEnabled(1, true);
        QVERIFY(waitForPhoto(*w.ctrl));
        QVERIFY(imagesEqual(fullTwoEnabled, w.ctrl->latestFrame()->resolveCpuImage()));
        QVERIFY(w.ctrl->flushPendingSave());
        const auto savedBefore = w.stored();
        const int undoBefore = w.ctrl->undoCount();

        const QString exportNormal = w.tmp.filePath(QStringLiteral("normal.jpg"));
        QSignalSpy expSpy(w.ctrl, &DevelopController::exportFinished);
        w.ctrl->startExport(exportNormal, 0, 0, 92, 0, 0, 0, false, false);
        QTRY_COMPARE_WITH_TIMEOUT(expSpy.size(), 1, 15000);
        QVERIFY(expSpy.first().at(0).toBool());

        // 开启“只看这一层”（图层 0）：画面逐像素等于参考图，不进撤销、不写磁盘
        w.lt->toggleIsolateLayer(0);
        QVERIFY(w.lt->isIsolatingLayer());
        QCOMPARE(w.lt->isolatedLayerIndex(), 0);
        QVERIFY(waitForPhoto(*w.ctrl));
        QVERIFY(w.ctrl->latestFrame()->isIsolatedMaskPreview);
        QVERIFY(imagesEqual(w.ctrl->latestFrame()->resolveCpuImage(), onlyLayer0Ref));
        QCOMPARE(w.ctrl->undoCount(), undoBefore);
        QVERIFY(w.stored() == savedBefore);

        // 只看一层期间导出：与未只看一层时逐字节完全相同
        expSpy.clear();
        const QString exportIsolated = w.tmp.filePath(QStringLiteral("isolated.jpg"));
        w.ctrl->startExport(exportIsolated, 0, 0, 92, 0, 0, 0, false, false);
        QTRY_COMPARE_WITH_TIMEOUT(expSpy.size(), 1, 15000);
        QVERIFY(expSpy.first().at(0).toBool());
        QCOMPARE(readAllBytes(exportIsolated), readAllBytes(exportNormal));

        // Agent get_scopes 不能复用孤立帧（应按全图层离线统计）
        QVERIFY(w.ctrl->agent()->startIpcServer(w.tmp.filePath(QStringLiteral("ipc")), QStringLiteral("win-iso")));
        const QJsonObject scopesIso = callRpcPumpingEvents(
            w.ctrl->agent()->endpointPath(), w.ctrl->agent()->bearerToken(),
            QStringLiteral("get_scopes"), QJsonObject{{QStringLiteral("target_photo_path"), w.ctrl->currentPath()}}, 1);
        QVERIFY(scopesIso.value(QStringLiteral("error")).isUndefined());
        const double lumaWhileIso = scopesIso.value(QStringLiteral("result")).toObject()
            .value(QStringLiteral("luma")).toObject().value(QStringLiteral("mean")).toDouble();

        // 100% 清晰小块（Detail ROI）在只看一层与退出后都能刷新
        w.ctrl->setActualSize();
        const uint64_t roiBefore = w.ctrl->worker().detailRoiCompletedCount();
        w.ctrl->requestDetailRoiNow();
        QTRY_VERIFY_WITH_TIMEOUT(w.ctrl->worker().detailRoiCompletedCount() > roiBefore, 10000);
        w.ctrl->toggleFitActual();

        // 把图层 1 停用，然后直接切到只看图层 1：停用的图层也要生效，且改其滑块画面必须变
        w.lt->setLayerEnabled(1, false);
        w.lt->toggleIsolateLayer(1);
        QCOMPARE(w.lt->isolatedLayerIndex(), 1);
        QVERIFY(waitForPhoto(*w.ctrl));
        const QImage disabledIsoBefore = w.ctrl->latestFrame()->resolveCpuImage();
        QVERIFY(!imagesEqual(disabledIsoBefore, onlyLayer0Ref));
        w.lt->setLocalAdjustment(1, QStringLiteral("exposureEv"), 2.5, false);
        QVERIFY(waitForPhoto(*w.ctrl));
        const QImage disabledIsoAfter = w.ctrl->latestFrame()->resolveCpuImage();
        QVERIFY(!imagesEqual(disabledIsoBefore, disabledIsoAfter));

        // 还原图层 1 并退出只看一层：画面完全回到全图层，Agent 统计与隔离期间一致
        w.lt->setLocalAdjustment(1, QStringLiteral("exposureEv"), -2.0, false);
        w.lt->setLayerEnabled(1, true);
        w.lt->exitMaskLayerIsolation();
        QVERIFY(!w.lt->isIsolatingLayer());
        QVERIFY(waitForPhoto(*w.ctrl));
        QVERIFY(!w.ctrl->latestFrame()->isIsolatedMaskPreview);
        QVERIFY(imagesEqual(w.ctrl->latestFrame()->resolveCpuImage(), fullTwoEnabled));

        const QJsonObject scopesFull = callRpcPumpingEvents(
            w.ctrl->agent()->endpointPath(), w.ctrl->agent()->bearerToken(),
            QStringLiteral("get_scopes"), QJsonObject{{QStringLiteral("target_photo_path"), w.ctrl->currentPath()}}, 2);
        const double lumaFull = scopesFull.value(QStringLiteral("result")).toObject()
            .value(QStringLiteral("luma")).toObject().value(QStringLiteral("mean")).toDouble();
        QVERIFY(std::abs(lumaWhileIso - lumaFull) < 0.02);
        w.ctrl->agent()->stopIpcServer();
    }

    void isolateAutoExitsOnEveryTrigger() {
        SubjectWindow w;
        QVERIFY(w.ready);
        w.ctrl->setAutoSaveTimerEnabled(false);
        const auto ensureTwoLayersAndIsolate = [&](int idx = 1) {
            if (w.lt->layerCount() < 2) {
                w.lt->clearAllLocalMasks();
                QCOMPARE(w.lt->addLayerWithComponent(0), 0);
                QCOMPARE(w.lt->addLayerWithComponent(1), 1);
            }
            w.window->property("inspectorDock").value<QObject*>()->setProperty("activeGroup", QStringLiteral("masks"));
            w.window->setProperty("inspectorVisible", true);
            QMetaObject::invokeMethod(w.window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("editing")));
            w.lt->setActiveTool(LocalToolsController::ToolLocalMasks);
            w.lt->toggleIsolateLayer(idx);
            QVERIFY(w.lt->isIsolatingLayer());
        };

        // 1. 删掉这一层
        ensureTwoLayersAndIsolate(1);
        w.lt->removeLayer(1);
        QVERIFY(!w.lt->isIsolatingLayer());

        // 2. 清空全部蒙版
        ensureTwoLayersAndIsolate(0);
        w.lt->clearAllLocalMasks();
        QVERIFY(!w.lt->isIsolatingLayer());

        // 3. 撤销后这一层不在了
        QCOMPARE(w.lt->addLayerWithComponent(0), 0);
        QCOMPARE(w.lt->addLayerWithComponent(1), 1);
        w.lt->toggleIsolateLayer(1);
        QVERIFY(w.lt->isIsolatingLayer());
        w.ctrl->undo();
        QVERIFY(!w.lt->isIsolatingLayer());

        // 4. 重做后这一层不在了（先删层、再撤销恢复层、隔离它、再重做删除）
        w.ctrl->redo();
        w.lt->removeLayer(1);
        w.ctrl->undo();
        QCOMPARE(w.lt->layerCount(), 2);
        w.lt->toggleIsolateLayer(1);
        QVERIFY(w.lt->isIsolatingLayer());
        w.ctrl->redo();
        QVERIFY(!w.lt->isIsolatingLayer());

        // 5. 离开局部蒙版面板（切到光线 / 污点修复 / 隐藏调整栏）
        ensureTwoLayersAndIsolate(0);
        w.window->property("inspectorDock").value<QObject*>()->setProperty("activeGroup", QStringLiteral("light"));
        QVERIFY(!w.lt->isIsolatingLayer());

        ensureTwoLayersAndIsolate(0);
        w.window->property("inspectorDock").value<QObject*>()->setProperty("activeGroup", QStringLiteral("heal"));
        QVERIFY(!w.lt->isIsolatingLayer());

        ensureTwoLayersAndIsolate(0);
        w.window->setProperty("inspectorVisible", false);
        QTRY_VERIFY(!w.lt->isIsolatingLayer());
        w.window->setProperty("inspectorVisible", true);

        // 6. 进入裁剪
        ensureTwoLayersAndIsolate(0);
        w.ctrl->setCropToolActive(true);
        QVERIFY(!w.lt->isIsolatingLayer());
        w.ctrl->setCropToolActive(false);

        // 7. 离开编辑（选片 / 纯预览）
        ensureTwoLayersAndIsolate(0);
        QMetaObject::invokeMethod(w.window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("selection")));
        QVERIFY(!w.lt->isIsolatingLayer());
        ensureTwoLayersAndIsolate(0);
        QMetaObject::invokeMethod(w.window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("preview")));
        QVERIFY(!w.lt->isIsolatingLayer());

        // 8. 切后台（ApplicationSuspended / ApplicationHidden）
        ensureTwoLayersAndIsolate(0);
        if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
            emit app->applicationStateChanged(Qt::ApplicationSuspended);
            QVERIFY(!w.lt->isIsolatingLayer());
            ensureTwoLayersAndIsolate(0);
            emit app->applicationStateChanged(Qt::ApplicationHidden);
            QVERIFY(!w.lt->isIsolatingLayer());
        }

        // 9. 导入对话框（cameraLayer）
        ensureTwoLayersAndIsolate(0);
        if (QObject* cam = w.window->findChild<QObject*>(QStringLiteral("cameraLayer"))) {
            QMetaObject::invokeMethod(cam, "open");
            QTRY_VERIFY(!w.lt->isIsolatingLayer());
            if (QObject* ws = cam->findChild<QObject*>(QStringLiteral("cameraWorkspace"))) {
                QMetaObject::invokeMethod(ws, "close");
                QTRY_VERIFY(!ws->property("visible").toBool());
            }
        }

        // 10. 助手接管
        ensureTwoLayersAndIsolate(0);
        w.ctrl->agent()->setExternalTakeoverEnabled(true);
        QVERIFY(w.ctrl->agent()->startIpcServer(w.tmp.filePath(QStringLiteral("ipc2")), QStringLiteral("win-take")));
        auto rpc = std::async(std::launch::async, [&] {
            return sendUdsRpc(
                w.ctrl->agent()->endpointPath(), w.ctrl->agent()->bearerToken(),
                QStringLiteral("apply_edits"),
                QJsonObject{
                    {QStringLiteral("session_id"), QStringLiteral("sess-1")},
                    {QStringLiteral("target_photo_path"), w.ctrl->currentPath()},
                    {QStringLiteral("changes"), QJsonObject{{QStringLiteral("exposure"), 0.2}}},
                    {QStringLiteral("provenance"), QJsonObject{
                        {QStringLiteral("source_kind"), QStringLiteral("agent_mcp")},
                        {QStringLiteral("source_note"), QStringLiteral("test")},
                        {QStringLiteral("source_timestamp_ms"), 1700000000000.0}}}
                }, 3);
        });
        QTRY_VERIFY_WITH_TIMEOUT(w.ctrl->agent()->confirmationPending(), 5000);
        w.ctrl->agent()->allowPendingTakeover();
        QTRY_VERIFY_WITH_TIMEOUT(w.ctrl->agent()->takeoverLocked(), 5000);
        QVERIFY(!w.lt->isIsolatingLayer());
        (void)rpc.get();
        w.ctrl->agent()->stopActiveTakeover();
        w.ctrl->agent()->stopIpcServer();

        // 11. 换照片
        ensureTwoLayersAndIsolate(0);
        w.ctrl->openFile(createPhoto(w.tmp.filePath(QStringLiteral("other.png")), {320, 240}));
        QVERIFY(!w.lt->isIsolatingLayer());
        QVERIFY(waitForPhoto(*w.ctrl));

        // 12. 关闭照片
        ensureTwoLayersAndIsolate(0);
        w.ctrl->clearPhoto();
        QVERIFY(!w.lt->isIsolatingLayer());

        // 13. 关窗口
        w.ctrl->openFile(w.photo);
        QVERIFY(waitForPhoto(*w.ctrl));
        ensureTwoLayersAndIsolate(0);
        w.window->close();
        QVERIFY(!w.lt->isIsolatingLayer());
    }

    void uiMenuAccessibilityResponsiveButtonsAndScreenshots() {
        // 六种语言、宽/中/窄栏宽检查三个识别按钮不截断、不溢出、不重叠
        const QStringList locales = {
            QStringLiteral("zh_CN"), QStringLiteral("en_US"), QStringLiteral("de_DE"),
            QStringLiteral("fr_FR"), QStringLiteral("ja_JP"), QStringLiteral("es_ES")
        };
        for (const QString& locale : locales) {
            QLocale::setDefault(QLocale(locale));
            SubjectWindow w;
            QVERIFY(w.ready);
            const QString lang = locale.left(2);
            for (const qreal width : {360.0, 304.0, 280.0}) {
                w.window->setProperty("inspectorWidth", width);
                QTest::qWait(40);
                QQuickItem* btnGroup = w.item("maskAutoSelectButtons");
                QVERIFY(btnGroup != nullptr);
                w.reveal(btnGroup);
                verifyItemReadable(btnGroup, lang);
                const QQuickItem* bSub = w.item("selectSubjectButton");
                const QQuickItem* bBg = w.item("selectBackgroundButton");
                const QQuickItem* bObj = w.item("selectObjectButton");
                QVERIFY(bSub && bBg && bObj);
                const int mode = btnGroup->property("layoutMode").toInt();
                QVERIFY(mode >= 1 && mode <= 3);
                if (mode == 1) {
                    QCOMPARE(bSub->y(), bBg->y());
                    QCOMPARE(bBg->y(), bObj->y());
                    QVERIFY(bSub->x() + bSub->width() <= bBg->x() + 0.5);
                    QVERIFY(bBg->x() + bBg->width() <= bObj->x() + 0.5);
                } else if (mode == 2) {
                    QCOMPARE(bSub->y(), bBg->y());
                    QVERIFY(bObj->y() > bSub->y() + bSub->height());
                } else {
                    QVERIFY(bBg->y() > bSub->y() + bSub->height());
                    QVERIFY(bObj->y() > bBg->y() + bBg->height());
                }
            }
            if (locale == QStringLiteral("de_DE") && !shotsDir_.isEmpty()) {
                QDir().mkpath(shotsDir_);
                w.window->setProperty("inspectorWidth", 280.0);
                QVERIFY(w.click("selectSubjectButton"));
                QTRY_COMPARE(w.layers().size(), size_t{1});
                QVERIFY(w.click("selectBackgroundButton"));
                QTRY_COMPARE(w.layers().size(), size_t{2});
                saveInspectorShot(w.window, QDir(shotsDir_).filePath(QStringLiteral("02-masks-narrow-de.png")));
            }
        }

        // 中文主验证：行按钮、无障碍名称、键盘焦点、⋯菜单、右键菜单、只看这一层与 3 张中文截图
        QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
        SubjectWindow w;
        QVERIFY(w.ready);
        w.window->setProperty("inspectorWidth", 304.0);
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.layers().size(), size_t{1});
        QVERIFY(w.click("selectBackgroundButton"));
        QTRY_COMPARE(w.layers().size(), size_t{2});
        w.lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 1.0, false);
        QVERIFY(waitForPhoto(*w.ctrl));

        QVERIFY(w.item("duplicateLayerButton_0") == nullptr);
        QVERIFY(w.item("invertLayerButton_0") != nullptr);
        QVERIFY(w.item("deleteLayerButton_0") != nullptr);
        QQuickItem* moreBtn = w.item("moreLayerButton_0");
        QVERIFY(moreBtn != nullptr);
        QCOMPARE(moreBtn->property("focusPolicy").toInt(), static_cast<int>(Qt::TabFocus));
        QAccessibleInterface* acc = QAccessible::queryAccessibleInterface(moreBtn);
        QVERIFY(acc != nullptr);
        QCOMPARE(acc->text(QAccessible::Name), QStringLiteral("更多图层操作"));

        if (!shotsDir_.isEmpty()) {
            QDir().mkpath(shotsDir_);
            saveInspectorShot(w.window, QDir(shotsDir_).filePath(QStringLiteral("01-masks-zh.png")));
        }

        // 点“⋯”打开菜单，验证条目顺序
        QVERIFY(w.click("moreLayerButton_0"));
        QObject* menu = w.window->findChild<QObject*>(QStringLiteral("maskLayerActionMenu"));
        QVERIFY(menu != nullptr);
        QTRY_VERIFY(menu->property("opened").toBool());
        auto* dupItem = menu->findChild<QObject*>(QStringLiteral("maskLayerMenuDuplicate"));
        auto* dupInvItem = menu->findChild<QObject*>(QStringLiteral("maskLayerMenuDuplicateInvert"));
        auto* isoItem = menu->findChild<QObject*>(QStringLiteral("maskLayerMenuIsolate"));
        QVERIFY(dupItem && dupInvItem && isoItem);
        QCOMPARE(dupItem->property("text").toString(), QStringLiteral("复制图层"));
        QCOMPARE(dupInvItem->property("text").toString(), QStringLiteral("复制并反转"));
        QCOMPARE(isoItem->property("text").toString(), QStringLiteral("只看这一层"));
        if (!shotsDir_.isEmpty()) {
            saveInspectorShot(w.window, QDir(shotsDir_).filePath(QStringLiteral("03-layer-menu-zh.png")));
        }

        // 通过点击菜单项开启“只看这一层”
        auto* isoQuick = qobject_cast<QQuickItem*>(isoItem);
        QVERIFY(isoQuick != nullptr);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, SubjectWindow::center(isoQuick));
        QTRY_VERIFY(w.lt->isIsolatingLayer());
        QTRY_VERIFY(!menu->property("opened").toBool());
        QCOMPARE(w.lt->isolatedLayerIndex(), 0);
        QVERIFY(w.visible("maskIsolationBanner"));
        QCOMPARE(w.text("maskIsolationBannerText"), QStringLiteral("只显示“主体”这一层的效果"));
        QVERIFY(w.visible("maskLayerIsolatedBadge_0"));
        QVERIFY(!w.visible("maskLayerIsolatedBadge_1"));
        QVERIFY(w.item("maskLayerRow_1")->opacity() < 0.8);
        if (!shotsDir_.isEmpty()) {
            saveInspectorShot(w.window, QDir(shotsDir_).filePath(QStringLiteral("04-isolate-layer-zh.png")));
        }

        // 右键图层 1 打开同一个菜单，并切到只看图层 1
        QQuickItem* row1 = w.item("maskLayerRow_1");
        QVERIFY(row1 != nullptr);
        w.reveal(row1);
        QTest::mouseClick(w.window, Qt::RightButton, {}, SubjectWindow::center(row1));
        QTRY_VERIFY(menu->property("opened").toBool());
        QCOMPARE(menu->property("targetLayerIndex").toInt(), 1);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, SubjectWindow::center(isoQuick));
        QTRY_COMPARE(w.lt->isolatedLayerIndex(), 1);
        QCOMPARE(w.text("maskIsolationBannerText"), QStringLiteral("只显示“背景”这一层的效果"));

        // 点提示条上的“显示全部”退出
        QVERIFY(w.click("maskIsolationShowAllButton"));
        QTRY_VERIFY(!w.lt->isIsolatingLayer());
        QVERIFY(!w.visible("maskIsolationBanner"));
        QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
    }

private:
    QString shotsDir_;
    QTemporaryDir cache_;
};

QTEST_MAIN(MaskLayersTests)
#include "mask_layers_tests.moc"
