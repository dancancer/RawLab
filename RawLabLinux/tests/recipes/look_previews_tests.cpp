#include "Bridge/DevelopController.h"
#include "Bridge/Recipes/LookPreviewCache.h"
#include "Bridge/Recipes/LookPreviewController.h"
#include "Bridge/Recipes/LookPreviewImageItem.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

using namespace rawlab;

namespace {

QString fixturePath(const QString& rel) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT)).filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(rel));
}

QImage makeSolidImage(int w, int h, const QColor& color) {
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(color);
    return img;
}

QImage makeRichChart(int w = 640, int h = 480) {
    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y) {
        const double fy = static_cast<double>(y) / std::max(1, h - 1);
        for (int x = 0; x < w; ++x) {
            const double fx = static_cast<double>(x) / std::max(1, w - 1);
            const double wave = 0.5 + 0.5 * std::sin(fx * 6.0) * std::cos(fy * 5.0);
            const int r = static_cast<int>(std::lround(std::clamp((0.15 + 0.72 * fx + 0.10 * wave) * 255.0, 0.0, 255.0)));
            const int g = static_cast<int>(std::lround(std::clamp((0.12 + 0.68 * fy + 0.15 * (1.0 - wave)) * 255.0, 0.0, 255.0)));
            const int b = static_cast<int>(std::lround(std::clamp((0.18 + 0.65 * (1.0 - fx) + 0.12 * fy) * 255.0, 0.0, 255.0)));
            img.setPixelColor(x, y, QColor(r, g, b));
        }
    }
    return img;
}

struct PixelDiffStats {
    double mae = -1.0;
    double p95 = -1.0;
    double maxChannel = -1.0;
};

PixelDiffStats compareThumbnailToFull(const QImage& thumb, const QImage& full) {
    PixelDiffStats out{};
    if (thumb.isNull() || full.isNull()) return out;
    const QImage a = thumb.convertToFormat(QImage::Format_RGBA8888);
    const QImage b = full.scaled(a.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                         .convertToFormat(QImage::Format_RGBA8888);
    if (a.size() != b.size() || a.isNull() || b.isNull()) return out;

    std::vector<double> diffs;
    diffs.reserve(static_cast<size_t>(a.width()) * static_cast<size_t>(a.height()) * 3u);
    double sum = 0.0;
    double maxD = 0.0;
    for (int y = 0; y < a.height(); ++y) {
        const uchar* pa = a.constScanLine(y);
        const uchar* pb = b.constScanLine(y);
        for (int x = 0; x < a.width(); ++x) {
            for (int c = 0; c < 3; ++c) {
                const double d = std::abs(static_cast<double>(pa[x * 4 + c]) - static_cast<double>(pb[x * 4 + c]));
                diffs.push_back(d);
                sum += d;
                if (d > maxD) maxD = d;
            }
        }
    }
    if (diffs.empty()) return out;
    std::sort(diffs.begin(), diffs.end());
    out.mae = sum / static_cast<double>(diffs.size());
    out.p95 = diffs[std::min(diffs.size() - 1u, static_cast<size_t>(static_cast<double>(diffs.size()) * 0.95))];
    out.maxChannel = maxD;
    return out;
}

bool waitSettled(DevelopController& ctrl, int timeoutMs = 20000) {
    return QTest::qWaitFor([&ctrl] {
        return ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.settledEpoch() > 0u && !ctrl.busy();
    }, timeoutMs);
}

bool waitLookPreviewsSettled(DevelopController& ctrl, int timeoutMs = 20000) {
    return QTest::qWaitFor([&ctrl] {
        auto* lp = ctrl.lookPreviews();
        return lp != nullptr &&
               !lp->isRunning() &&
               lp->pendingMasterRecipeIds().isEmpty() &&
               lp->pendingBundledLookIds().isEmpty() &&
               !ctrl.busy();
    }, timeoutMs);
}

}  // namespace

class LookPreviewsTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    // 1. 纯缓存与计划测试：旧图保留并逐张替换、失败退回图标、取消不退回、换照立清、可视优先与上限淘汰。
    void testCacheStaleRetentionFailureWindowAndCap() {
        const DisplayColorPipelineConfig colorCfg{};
        DarkroomState stA{};
        stA.params.exposureEv = 0.20f;
        stA.params.lookStrength = 0.60f;

        const auto keyA1 = LookPreviewPlan::makeBundledLookKey(
            QStringLiteral("photo-a#1"), stA, false, false, false, colorCfg, std::nullopt);
        QVERIFY(keyA1.has_value());

        // 仅切换选中的内置外观不改变基线键；改变外观强度必须改变基线键。
        DarkroomState stAOtherLook = stA;
        stAOtherLook.lookKind = QStringLiteral("builtin");
        stAOtherLook.lookId = QStringLiteral("look-2");
        stAOtherLook.params.lookPath = "/tmp/look-2.cube";
        const auto keyASame = LookPreviewPlan::makeBundledLookKey(
            QStringLiteral("photo-a#1"), stAOtherLook, false, false, false, colorCfg, std::nullopt);
        QCOMPARE(*keyA1, *keyASame);

        DarkroomState stAStrength = stA;
        stAStrength.params.lookStrength = 1.0f;
        const auto keyAStrength = LookPreviewPlan::makeBundledLookKey(
            QStringLiteral("photo-a#1"), stAStrength, false, false, false, colorCfg, std::nullopt);
        QVERIFY(*keyA1 != *keyAStrength);

        // 大师配方基线键不受外观强度影响，但受曝光、白平衡、局部蒙版变化影响。
        const auto rKey1 = LookPreviewPlan::makeMasterRecipeKey(
            QStringLiteral("photo-a#1"), stA, false, false, false, colorCfg, std::nullopt);
        const auto rKeyStrength = LookPreviewPlan::makeMasterRecipeKey(
            QStringLiteral("photo-a#1"), stAStrength, false, false, false, colorCfg, std::nullopt);
        QCOMPARE(*rKey1, *rKeyStrength);

        DarkroomState stAExp = stA;
        stAExp.params.exposureEv = 0.85f;
        const auto rKeyExp = LookPreviewPlan::makeMasterRecipeKey(
            QStringLiteral("photo-a#1"), stAExp, false, false, false, colorCfg, std::nullopt);
        QVERIFY(*rKey1 != *rKeyExp);

        // 缓存：同照片改参数保留旧图并全部重新入队，算好逐张换新，失败退回空，换照立清。
        LookPreviewCache cache(4u);
        QCOMPARE(cache.maxEntries(), size_t(4u));

        const QStringList ordered = {
            QStringLiteral("L0"), QStringLiteral("L1"), QStringLiteral("L2"),
            QStringLiteral("L3"), QStringLiteral("L4"), QStringLiteral("L5")
        };
        const QSet<QString> visible = {QStringLiteral("L1"), QStringLiteral("L2")};

        bool cleared = false;
        QVERIFY(cache.syncKey(LookPreviewDomain::BundledLook, keyA1, &cleared));
        QCOMPARE(cleared, false);
        const uint64_t gen1 = cache.generation(LookPreviewDomain::BundledLook);
        const QImage oldImg1 = makeSolidImage(16, 12, QColor(200, 40, 40));
        const QImage oldImg2 = makeSolidImage(16, 12, QColor(40, 200, 40));
        QVERIFY(cache.accept(LookPreviewDomain::BundledLook, QStringLiteral("L1"), oldImg1, gen1, *keyA1));
        QVERIFY(cache.accept(LookPreviewDomain::BundledLook, QStringLiteral("L2"), oldImg2, gen1, *keyA1));

        // 改参数：同源同步，旧图仍在且标为 stale，待算队列包含全部可见项。
        QVERIFY(cache.syncKey(LookPreviewDomain::BundledLook, keyAStrength, &cleared));
        QCOMPARE(cleared, false);
        QCOMPARE(cache.imageFor(LookPreviewDomain::BundledLook, QStringLiteral("L1"), QStringLiteral("photo-a#1")).pixelColor(0, 0),
                 QColor(200, 40, 40));
        QCOMPARE(cache.imageFor(LookPreviewDomain::BundledLook, QStringLiteral("L2"), QStringLiteral("photo-a#1")).pixelColor(0, 0),
                 QColor(40, 200, 40));
        QVERIFY(cache.isStale(LookPreviewDomain::BundledLook, QStringLiteral("L1")));
        const QStringList pendingAfterEdit = cache.pendingIds(
            LookPreviewDomain::BundledLook, true, ordered, visible, 1);
        QCOMPARE(pendingAfterEdit.at(0), QStringLiteral("L1"));
        QCOMPARE(pendingAfterEdit.at(1), QStringLiteral("L2"));
        // 邻近项按距离和“下方优先”排序：L3 在 L2 下方距离 1，L0 在 L1 上方距离 1；L4/L5 在窗口外。
        QCOMPARE(pendingAfterEdit.at(2), QStringLiteral("L3"));
        QCOMPARE(pendingAfterEdit.at(3), QStringLiteral("L0"));
        QVERIFY(!pendingAfterEdit.contains(QStringLiteral("L4")));
        QVERIFY(!pendingAfterEdit.contains(QStringLiteral("L5")));

        // 取消不标失败，旧图仍在。
        cache.cancelInFlight(LookPreviewDomain::BundledLook);
        QVERIFY(!cache.hasFailed(LookPreviewDomain::BundledLook, QStringLiteral("L1")));
        QVERIFY(!cache.imageFor(LookPreviewDomain::BundledLook, QStringLiteral("L1"), QStringLiteral("photo-a#1")).isNull());

        // 算好一张换一张；另一张失败则清掉旧图退回图标。
        const uint64_t gen2 = cache.generation(LookPreviewDomain::BundledLook);
        const QImage newImg1 = makeSolidImage(16, 12, QColor(20, 60, 220));
        QVERIFY(cache.accept(LookPreviewDomain::BundledLook, QStringLiteral("L1"), newImg1, gen2, *keyAStrength));
        QCOMPARE(cache.imageFor(LookPreviewDomain::BundledLook, QStringLiteral("L1"), QStringLiteral("photo-a#1")).pixelColor(0, 0),
                 QColor(20, 60, 220));
        QVERIFY(!cache.isStale(LookPreviewDomain::BundledLook, QStringLiteral("L1")));

        bool removedExisting = false;
        QVERIFY(cache.markFailed(LookPreviewDomain::BundledLook, QStringLiteral("L2"), gen2, *keyAStrength, &removedExisting));
        QVERIFY(removedExisting);
        QVERIFY(cache.imageFor(LookPreviewDomain::BundledLook, QStringLiteral("L2"), QStringLiteral("photo-a#1")).isNull());

        // 共享缓存上限 4：大师配方 + 内置外观合计不超过 4，优先保留受保护的可见项。
        QVERIFY(cache.syncKey(LookPreviewDomain::MasterRecipe, rKey1));
        const uint64_t rGen = cache.generation(LookPreviewDomain::MasterRecipe);
        std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash> protectedSet;
        protectedSet.insert(LookPreviewItemId{LookPreviewDomain::BundledLook, QStringLiteral("L1")});
        for (int i = 0; i < 5; ++i) {
            QVERIFY(cache.accept(
                LookPreviewDomain::MasterRecipe,
                QStringLiteral("R%1").arg(i),
                makeSolidImage(16, 12, QColor(10 * i, 100, 120)),
                rGen,
                *rKey1,
                protectedSet
            ));
        }
        QVERIFY(cache.totalCount() <= 4u);
        QVERIFY(cache.hasImage(LookPreviewDomain::BundledLook, QStringLiteral("L1")));

        // 换照片后立刻清空，绝不返回上一张照片的图。
        const auto keyB = LookPreviewPlan::makeBundledLookKey(
            QStringLiteral("photo-b#2"), stA, false, false, false, colorCfg, std::nullopt);
        QVERIFY(cache.syncKey(LookPreviewDomain::BundledLook, keyB, &cleared));
        QVERIFY(cleared);
        QCOMPARE(cache.domainCount(LookPreviewDomain::BundledLook), size_t(0u));
        QVERIFY(cache.imageFor(LookPreviewDomain::BundledLook, QStringLiteral("L1"), QStringLiteral("photo-b#2")).isNull());
    }

    // 2. 控制器端到端生命周期：不可见不算、忙时让路、同照改参旧图保留换新、失败退回、换照立清、缓存上限与 QML 尺寸不跳动。
    void testControllerLifecyclePriorityFallbackAndQmlLayout() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString photoA = tmp.filePath(QStringLiteral("a.dng"));
        const QString photoB = tmp.filePath(QStringLiteral("b.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photoA));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photoB));

        DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);
        auto* lp = ctrl.lookPreviews();
        QVERIFY(lp != nullptr);
        lp->setRefreshDebounceMs(10);
        lp->setNeighborPadding(2);

        const QVariantList recipes = ctrl.masterRecipes();
        const QVariantList bundled = ctrl.bundledLooks();
        QVERIFY(recipes.size() >= 6);
        QVERIFY(bundled.size() >= 12);
        const QString r0 = recipes.at(0).toMap().value(QStringLiteral("id")).toString();
        const QString r1 = recipes.at(1).toMap().value(QStringLiteral("id")).toString();
        const QString b0 = bundled.at(0).toMap().value(QStringLiteral("id")).toString();
        const QString b1 = bundled.at(1).toMap().value(QStringLiteral("id")).toString();
        const QString bFar = bundled.last().toMap().value(QStringLiteral("id")).toString();

        ctrl.openFile(photoA);
        QVERIFY(waitSettled(ctrl));

        // 面板未打开 / 没有可见项 / 窗口不在前台 / 列表收起：0 张小图渲染。
        lp->setPanelVisible(true);
        QTest::qWait(40);
        QCOMPARE(lp->cachedCount(), size_t(0u));

        lp->setWindowActive(false);
        lp->setVisibleMasterRecipeIds({r0, r1});
        lp->setVisibleBundledLookIds({b0, b1});
        QTest::qWait(40);
        QCOMPARE(lp->cachedCount(), size_t(0u));

        lp->setWindowActive(true);
        lp->setRecipesExpanded(false);
        lp->setBundledExpanded(false);
        QTest::qWait(40);
        QCOMPARE(lp->cachedCount(), size_t(0u));

        // 主画面交互拖滑杆（gestureActive）时让路不算小图。
        lp->setRecipesExpanded(true);
        lp->setBundledExpanded(true);
        lp->setVisibleMasterRecipeIds({r0, r1});
        lp->setVisibleBundledLookIds({b0, b1});
        lp->setPanelVisible(false);
        ctrl.setExposureEv(0.25, true);  // 开始交互手势
        lp->setPanelVisible(true);
        QTest::qWait(40);
        QCOMPARE(lp->cachedCount(), size_t(0u));

        // 松开滑杆并主画面稳定后，可见项与邻近项自动出图，远离可视区的 bFar 不算。
        ctrl.setExposureEv(0.25, false);
        QVERIFY(waitSettled(ctrl));
        QVERIFY(waitLookPreviewsSettled(ctrl));
        const QImage r0Old = lp->liveImage(LookPreviewDomain::MasterRecipe, r0);
        const QImage b0Old = lp->liveImage(LookPreviewDomain::BundledLook, b0);
        QVERIFY(!r0Old.isNull());
        QVERIFY(!b0Old.isNull());
        QVERIFY(lp->liveImage(LookPreviewDomain::BundledLook, bFar).isNull());

        // 同一张照片改参数：交互期间旧图一直保留不闪回图标；稳定算好后换成新图。
        ctrl.setExposureEv(1.40, true);
        QVERIFY(!lp->liveImage(LookPreviewDomain::MasterRecipe, r0).isNull());
        QVERIFY(!lp->liveImage(LookPreviewDomain::BundledLook, b0).isNull());
        QCOMPARE(lp->liveImage(LookPreviewDomain::BundledLook, b0).constBits()[0], b0Old.constBits()[0]);
        QVERIFY(!lp->pendingBundledLookIds().isEmpty());

        ctrl.setExposureEv(1.40, false);
        QVERIFY(waitSettled(ctrl));
        QVERIFY(waitLookPreviewsSettled(ctrl));
        const QImage b0New = lp->liveImage(LookPreviewDomain::BundledLook, b0);
        QVERIFY(!b0New.isNull());
        QVERIFY(compareThumbnailToFull(b0Old, b0New).mae > 5.0);

        // 缓存上限生效。
        lp->setMaxCachedEntries(3u);
        QVERIFY(lp->cachedCount() <= 3u);
        lp->setMaxCachedEntries(LookPreviewPlan::kDefaultMaxCachedEntries);

        // 模拟外观被删/失效：单项立清并可重算；无效项失败静默退回占位且不弹全局错误。
        lp->invalidateBundledLook(b0);
        QVERIFY(lp->liveImage(LookPreviewDomain::BundledLook, b0).isNull());
        QVERIFY(waitLookPreviewsSettled(ctrl));
        QVERIFY(!lp->liveImage(LookPreviewDomain::BundledLook, b0).isNull());
        QVERIFY(ctrl.errorMessage().isEmpty());

        // 换照片后立刻为空，绝不残留上一张照片的小图。
        ctrl.openFile(photoB);
        QCOMPARE(lp->cachedCount(), size_t(0u));
        QVERIFY(lp->liveImage(LookPreviewDomain::MasterRecipe, r0).isNull());
        QVERIFY(lp->liveImage(LookPreviewDomain::BundledLook, b0).isNull());
        QVERIFY(waitSettled(ctrl));
        QVERIFY(waitLookPreviewsSettled(ctrl));
        QVERIFY(!lp->liveImage(LookPreviewDomain::BundledLook, b0).isNull());
        QVERIFY(ctrl.errorMessage().isEmpty());

        // 内存吃紧清理。
        lp->clearForMemoryPressure();
        QCOMPARE(lp->cachedCount(), size_t(0u));

        // 验证 QML LooksPanel 尺寸统一、4:3 比例、大师配方 60x45 且出图前后版面高度不跳动。
        QQmlEngine engine;
        QQmlComponent comp(&engine);
        comp.setData(
            "import QtQuick\nimport RawLabLinux\nWindow {\n"
            "  id: testWin\n"
            "  width: 320; height: 900; visible: true\n"
            "  required property var controller\n"
            "  LooksPanel { x: 10; y: 10; width: 284; panelActive: true; controller: testWin.controller }\n"
            "}\n",
            QUrl(QStringLiteral("qrc:/test_looks_preview_layout.qml"))
        );
        QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
        std::unique_ptr<QObject> winObj(comp.createWithInitialProperties({
            {QStringLiteral("controller"), QVariant::fromValue(&ctrl)}
        }));
        QVERIFY(winObj != nullptr);
        auto* window = qobject_cast<QQuickWindow*>(winObj.get());
        QVERIFY(window != nullptr);
        QCoreApplication::processEvents();
        QTest::qWait(30);

        auto findQuickItemByName = [](QQuickItem* rootItem, const QString& name) -> QQuickItem* {
            std::function<QQuickItem*(QQuickItem*)> walk = [&](QQuickItem* item) -> QQuickItem* {
                if (!item) return nullptr;
                if (item->objectName() == name) return item;
                for (QQuickItem* child : item->childItems()) {
                    if (QQuickItem* found = walk(child)) return found;
                }
                return nullptr;
            };
            return walk(rootItem);
        };
        QQuickItem* contentRoot = window->contentItem();
        auto* recipeRow = findQuickItemByName(contentRoot, QStringLiteral("masterRecipeRow_%1").arg(r0));
        auto* recipeImg = findQuickItemByName(contentRoot, QStringLiteral("masterRecipeLivePreview_%1").arg(r0));
        auto* bundledCard = findQuickItemByName(contentRoot, QStringLiteral("bundledLookCard_%1").arg(b0));
        auto* bundledImg = findQuickItemByName(contentRoot, QStringLiteral("bundledLookLivePreview_%1").arg(b0));
        QVERIFY(recipeRow && recipeImg && bundledCard && bundledImg);

        const qreal recipeRowHBefore = recipeRow->implicitHeight();
        const qreal bundledCardHBefore = bundledCard->implicitHeight();
        QVERIFY(recipeImg->width() > 60.0);
        QVERIFY(bundledImg->width() > 60.0);
        QVERIFY(std::abs(recipeImg->width() - bundledImg->width()) < 1.5);
        const double recipeRatio = recipeImg->width() / std::max(1.0, recipeImg->height());
        const double bundledRatio = bundledImg->width() / std::max(1.0, bundledImg->height());
        QVERIFY2(std::abs(recipeRatio - (4.0 / 3.0)) < 0.04,
                 qPrintable(QStringLiteral("unexpected recipe aspect ratio: %1").arg(recipeRatio)));
        QVERIFY2(std::abs(bundledRatio - (4.0 / 3.0)) < 0.04,
                 qPrintable(QStringLiteral("unexpected bundled aspect ratio: %1").arg(bundledRatio)));

        QVERIFY(waitLookPreviewsSettled(ctrl));
        QTRY_VERIFY_WITH_TIMEOUT(recipeImg->property("hasPreview").toBool(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(bundledImg->property("hasPreview").toBool(), 5000);
        QCOMPARE(recipeRow->implicitHeight(), recipeRowHBefore);
        QCOMPARE(bundledCard->implicitHeight(), bundledCardHBefore);
        window->close();
    }

    // 3. 像素一致验证：RAW（含曝光/白平衡/90°旋转/径向蒙版/60%强度）、JPEG、TIFF、HDR->SDR。
    // 允许偏差：MAE < 3.5，P95 < 10.0（0..255 sRGB 刻度，与 Mac 版一致）。
    void testPixelFidelityRawJpegTiffAndHdr() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        constexpr double kMaxMae = 3.5;
        constexpr double kMaxP95 = 10.0;

        auto verifyCase = [&](const QString& label,
                              const QString& photoPath,
                              const std::function<void(DevelopController&)>& applyBaseEdits,
                              bool checkStrengthDiff) {
            DevelopController ctrl;
            ctrl.setDataDir(tmp.filePath(QStringLiteral("data_%1").arg(label)));
            ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
            ctrl.setPreviewLongEdge(800);
            ctrl.setAutoSaveTimerEnabled(false);
            ctrl.openFile(photoPath);
            QVERIFY2(waitSettled(ctrl), qPrintable(label + QStringLiteral(" open failed")));

            applyBaseEdits(ctrl);
            QVERIFY2(waitSettled(ctrl), qPrintable(label + QStringLiteral(" base edits failed")));

            const QString lookColor = QStringLiteral("RawLab_look_portra_400_sRGB_v1");
            const QString lookBw = QStringLiteral("RawLab_look_tmax_100_sRGB_v1");
            const QString recipeId = QStringLiteral("hamada_daylight_v2");

            auto* lp = ctrl.lookPreviews();
            lp->setRefreshDebounceMs(0);
            lp->setNeighborPadding(0);
            lp->setPanelVisible(true);
            lp->setVisibleBundledLookIds({lookColor, lookBw});
            lp->setVisibleMasterRecipeIds({recipeId});
            QVERIFY2(waitLookPreviewsSettled(ctrl), qPrintable(label + QStringLiteral(" previews did not settle")));

            const QImage thumbColor = lp->liveImage(LookPreviewDomain::BundledLook, lookColor);
            const QImage thumbBw = lp->liveImage(LookPreviewDomain::BundledLook, lookBw);
            const QImage thumbRecipe = lp->liveImage(LookPreviewDomain::MasterRecipe, recipeId);
            QVERIFY(!thumbColor.isNull());
            QVERIFY(!thumbBw.isNull());
            QVERIFY(!thumbRecipe.isNull());

            // 彩色与黑白外观小图必须有肉眼可见差异。
            QVERIFY(compareThumbnailToFull(thumbColor, thumbBw).mae > 3.0);

            if (checkStrengthDiff) {
                const double savedStrength = ctrl.lookStrength();
                ctrl.setLookStrength(1.0, false);
                QVERIFY(waitSettled(ctrl));
                QVERIFY(waitLookPreviewsSettled(ctrl));
                const QImage thumbColor100 = lp->liveImage(LookPreviewDomain::BundledLook, lookColor);
                QVERIFY(!thumbColor100.isNull());
                QVERIFY(compareThumbnailToFull(thumbColor, thumbColor100).mae > 0.5);
                ctrl.setLookStrength(savedStrength, false);
                QVERIFY(waitSettled(ctrl));
            }

            // 点选彩色内置外观后比对主画面缩小图。
            ctrl.applyBundledLook(lookColor);
            QVERIFY(waitSettled(ctrl));
            const PixelDiffStats diffColor = compareThumbnailToFull(thumbColor, ctrl.latestFrame()->resolveCpuImage());
            std::printf("  [Fidelity %s] %s -> MAE=%.2f P95=%.2f Max=%.1f\n",
                        qPrintable(label), qPrintable(lookColor), diffColor.mae, diffColor.p95, diffColor.maxChannel);
            QVERIFY2(diffColor.mae < kMaxMae && diffColor.p95 < kMaxP95,
                     qPrintable(QStringLiteral("%1 %2 mismatch MAE=%3 P95=%4").arg(label, lookColor).arg(diffColor.mae).arg(diffColor.p95)));

            // 点选黑白内置外观后比对主画面缩小图。
            ctrl.applyBundledLook(lookBw);
            QVERIFY(waitSettled(ctrl));
            const PixelDiffStats diffBw = compareThumbnailToFull(thumbBw, ctrl.latestFrame()->resolveCpuImage());
            std::printf("  [Fidelity %s] %s -> MAE=%.2f P95=%.2f Max=%.1f\n",
                        qPrintable(label), qPrintable(lookBw), diffBw.mae, diffBw.p95, diffBw.maxChannel);
            QVERIFY2(diffBw.mae < kMaxMae && diffBw.p95 < kMaxP95,
                     qPrintable(QStringLiteral("%1 %2 mismatch MAE=%3 P95=%4").arg(label, lookBw).arg(diffBw.mae).arg(diffBw.p95)));

            // 点选大师配方后比对主画面缩小图。
            ctrl.applyMasterRecipe(recipeId);
            QVERIFY(waitSettled(ctrl));
            const PixelDiffStats diffRecipe = compareThumbnailToFull(thumbRecipe, ctrl.latestFrame()->resolveCpuImage());
            std::printf("  [Fidelity %s] %s -> MAE=%.2f P95=%.2f Max=%.1f\n",
                        qPrintable(label), qPrintable(recipeId), diffRecipe.mae, diffRecipe.p95, diffRecipe.maxChannel);
            QVERIFY2(diffRecipe.mae < kMaxMae && diffRecipe.p95 < kMaxP95,
                     qPrintable(QStringLiteral("%1 %2 mismatch MAE=%3 P95=%4").arg(label, recipeId).arg(diffRecipe.mae).arg(diffRecipe.p95)));
            std::fflush(stdout);
        };

        // A. SDR RAW + 曝光 + 白平衡 + 90°旋转 + 径向蒙版 + 外观强度 60%
        const QString rawCopy = tmp.filePath(QStringLiteral("fidelity-raw.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), rawCopy));
        verifyCase(QStringLiteral("RAW-Masked-60pct"), rawCopy, [](DevelopController& ctrl) {
            ctrl.setExposureEv(0.35, false);
            ctrl.setWbTempKelvin(5900.0, false);
            ctrl.setWbTint(6.0, false);
            ctrl.rotateRight90();
            ctrl.setLookStrength(0.60, false);
            const int layerIdx = ctrl.localTools()->addLayerWithComponent(1);  // 径向渐变蒙版
            QVERIFY(layerIdx >= 0);
            ctrl.localTools()->setLocalAdjustment(layerIdx, QStringLiteral("exposureEv"), 0.45, false);
        }, true);

        // B. JPEG + 曝光 + 相对白平衡 + 强度 60%
        const QString jpgPath = tmp.filePath(QStringLiteral("fidelity.jpg"));
        QVERIFY(makeRichChart(640, 480).save(jpgPath, "JPEG", 94));
        verifyCase(QStringLiteral("JPEG-60pct"), jpgPath, [](DevelopController& ctrl) {
            ctrl.setExposureEv(-0.25, false);
            ctrl.setWbTempKelvin(6100.0, false);
            ctrl.setLookStrength(0.60, false);
        }, true);

        // C. TIFF（经核心库写出真实 16-bit TIFF）+ 曝光 + 强度 75%
        const QString tifPath = tmp.filePath(QStringLiteral("fidelity.tif"));
        {
            DevelopController exporter;
            exporter.setDataDir(tmp.filePath(QStringLiteral("data_tif_gen")));
            exporter.setGpuMode(SONY2FUJI_GPU_OFF);
            exporter.setAutoSaveTimerEnabled(false);
            exporter.openFile(jpgPath);
            QVERIFY(waitSettled(exporter));
            QSignalSpy expSpy(&exporter, &DevelopController::exportFinished);
            exporter.startExport(
                tifPath,
                static_cast<int>(ExportOptions::Format::Tiff16),
                static_cast<int>(SONY2FUJI_EXPORT_COLOR_SRGB),
                95,
                0,
                0,
                0,
                false,
                false
            );
            QVERIFY(expSpy.wait(15000));
            QVERIFY(expSpy.at(0).at(0).toBool());
        }
        verifyCase(QStringLiteral("TIFF-75pct"), tifPath, [](DevelopController& ctrl) {
            ctrl.setExposureEv(0.20, false);
            ctrl.setLookStrength(0.75, false);
        }, false);

        // D. HDR 增益图照片（Linux 上按 SDR 底图编辑）
        const QString hdrSrc = fixturePath(QStringLiteral("hdr/chart-apple-gainmap.heic"));
        QVERIFY(QFileInfo::exists(hdrSrc));
        const QString hdrCopy = tmp.filePath(QStringLiteral("fidelity-hdr.heic"));
        QVERIFY(QFile::copy(hdrSrc, hdrCopy));
        verifyCase(QStringLiteral("HDR-as-SDR"), hdrCopy, [](DevelopController& ctrl) {
            ctrl.setExposureEv(0.15, false);
            ctrl.setLookStrength(0.60, false);
        }, false);
    }

    // 4. 实时预览开关：关掉清缓存且后续全链路 0 计算、算到一半关掉不回写、重开立出图、不产生撤销/修改、可无照切换。
    void testLivePreviewSwitchBehavior() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString photoA = tmp.filePath(QStringLiteral("sw-a.dng"));
        const QString photoB = tmp.filePath(QStringLiteral("sw-b.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photoA));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photoB));

        DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);
        auto* lp = ctrl.lookPreviews();
        QVERIFY(lp != nullptr);
        lp->setRefreshDebounceMs(10);
        lp->setNeighborPadding(1);

        // 没打开照片时默认打开，也能直接切换。
        QCOMPARE(lp->livePreviewsEnabled(), true);
        lp->setLivePreviewsEnabled(false);
        QCOMPARE(lp->livePreviewsEnabled(), false);
        lp->setLivePreviewsEnabled(true);
        QCOMPARE(lp->livePreviewsEnabled(), true);

        const QString r0 = ctrl.masterRecipes().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString r1 = ctrl.masterRecipes().at(1).toMap().value(QStringLiteral("id")).toString();
        const QString b0 = ctrl.bundledLooks().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString b1 = ctrl.bundledLooks().at(1).toMap().value(QStringLiteral("id")).toString();
        const QString b2 = ctrl.bundledLooks().at(2).toMap().value(QStringLiteral("id")).toString();

        ctrl.openFile(photoA);
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(ctrl.hasModifiedAdjustments(), false);
        QCOMPARE(ctrl.undoCount(), 0);

        lp->setPanelVisible(true);
        lp->setVisibleMasterRecipeIds({r0, r1});
        lp->setVisibleBundledLookIds({b0, b1});
        QVERIFY(waitLookPreviewsSettled(ctrl));
        QVERIFY(lp->hasLiveImage(LookPreviewDomain::MasterRecipe, r0));
        QVERIFY(lp->hasLiveImage(LookPreviewDomain::BundledLook, b0));

        // 1) 关掉开关：两份列表缓存立清，不产生撤销与修改标记；后续改参、换照、滚动、失焦重焦、开关面板均 0 计算。
        lp->setLivePreviewsEnabled(false);
        QCOMPARE(lp->cachedCount(), size_t(0u));
        QVERIFY(!lp->hasLiveImage(LookPreviewDomain::MasterRecipe, r0));
        QVERIFY(!lp->hasLiveImage(LookPreviewDomain::BundledLook, b0));
        QCOMPARE(lp->isDebounceActive(), false);
        QCOMPARE(ctrl.undoCount(), 0);
        QCOMPARE(ctrl.hasModifiedAdjustments(), false);

        const uint64_t dispatchesAfterOff = lp->renderDispatchCount();
        ctrl.setExposureEv(0.40, false);
        QVERIFY(waitSettled(ctrl));
        lp->setVisibleBundledLookIds({b1, b2});
        lp->setWindowActive(false);
        lp->setWindowActive(true);
        lp->setPanelVisible(false);
        lp->setPanelVisible(true);
        ctrl.openFile(photoB);
        QVERIFY(waitSettled(ctrl));
        QTest::qWait(50);
        QCOMPARE(lp->renderDispatchCount(), dispatchesAfterOff);
        QCOMPARE(lp->cachedCount(), size_t(0u));
        QCOMPARE(lp->isDebounceActive(), false);

        // 2) 重新打开：不需要滚动或重开面板，当前可见项立刻出图，且仍不产生撤销或修改标记。
        const int undoBeforeOn = ctrl.undoCount();
        const bool modBeforeOn = ctrl.hasModifiedAdjustments();
        lp->setLivePreviewsEnabled(true);
        QVERIFY(waitLookPreviewsSettled(ctrl));
        QVERIFY(lp->renderDispatchCount() > dispatchesAfterOff);
        QVERIFY(lp->hasLiveImage(LookPreviewDomain::MasterRecipe, r0));
        QVERIFY(lp->hasLiveImage(LookPreviewDomain::BundledLook, b1));
        QCOMPARE(ctrl.undoCount(), undoBeforeOn);
        QCOMPARE(ctrl.hasModifiedAdjustments(), modBeforeOn);

        // 3) 正在算的时候关掉：那一张算完也不会再出现。
        lp->clearForMemoryPressure();
        lp->scheduleActivePreviews(true);
        QVERIFY(lp->isRunning());
        lp->setLivePreviewsEnabled(false);
        QVERIFY(ctrl.worker().waitForIdle(10000));
        QCoreApplication::processEvents();
        QTest::qWait(30);
        QCOMPARE(lp->cachedCount(), size_t(0u));
        QVERIFY(!lp->hasLiveImage(LookPreviewDomain::MasterRecipe, r0));
        QVERIFY(!lp->hasLiveImage(LookPreviewDomain::BundledLook, b1));
    }

    // 5. 开关持久化、损坏兜底、保留未知字段，以及 QML 两处同步按钮、版面不跳动与读屏文案。
    void testLivePreviewSwitchPersistenceAndQmlSync() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dataDir = tmp.filePath(QStringLiteral("pref-data"));
        const QString settingsFile = QDir(dataDir).filePath(QStringLiteral("Looks/settings.json"));

        // 空目录默认打开；写入未知字段后切换开关应保留未知字段并持久化。
        {
            DevelopController c1;
            c1.setDataDir(dataDir);
            QCOMPARE(c1.lookPreviews()->livePreviewsEnabled(), true);
            QDir(dataDir).mkpath(QStringLiteral("Looks"));
            QFile f(settingsFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(R"({"version":1,"future_pref":"keep-me"})");
            f.close();

            c1.lookPreviews()->setLivePreviewsEnabled(false);
            QCOMPARE(c1.lookPreviews()->livePreviewsEnabled(), false);
        }

        // 重建控制器：记住上次的关闭状态，且保留未知字段。
        {
            QFile f(settingsFile);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QJsonObject saved = QJsonDocument::fromJson(f.readAll()).object();
            QCOMPARE(saved.value(QStringLiteral("version")).toInt(), 1);
            QCOMPARE(saved.value(QStringLiteral("live_previews")).toBool(true), false);
            QCOMPARE(saved.value(QStringLiteral("future_pref")).toString(), QStringLiteral("keep-me"));

            DevelopController c2;
            c2.setDataDir(dataDir);
            QCOMPARE(c2.lookPreviews()->livePreviewsEnabled(), false);
        }

        // 写坏或类型错误的设置文件：均当作打开。
        for (const QByteArray& badPayload : {QByteArray("{not-json"), QByteArray(R"({"live_previews":"off"})")}) {
            QFile f(settingsFile);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(badPayload);
            f.close();
            DevelopController cBad;
            cBad.setDataDir(dataDir);
            QCOMPARE(cBad.lookPreviews()->livePreviewsEnabled(), true);
        }

        // QML 两处按钮同步、卡片高度不变、读屏文案与提示完整。
        DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("qml-data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(240);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.lookPreviews()->setRefreshDebounceMs(10);
        const QString dng = tmp.filePath(QStringLiteral("qml.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), dng));
        ctrl.openFile(dng);
        QVERIFY(waitSettled(ctrl));

        QQmlEngine engine;
        QQmlComponent comp(&engine);
        comp.setData(
            "import QtQuick\nimport RawLabLinux\nWindow {\n"
            "  id: testWin\n"
            "  width: 320; height: 900; visible: true\n"
            "  required property var controller\n"
            "  LooksPanel { x: 10; y: 10; width: 284; panelActive: true; controller: testWin.controller }\n"
            "}\n",
            QUrl(QStringLiteral("qrc:/test_looks_switch_sync.qml"))
        );
        QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
        std::unique_ptr<QObject> winObj(comp.createWithInitialProperties({
            {QStringLiteral("controller"), QVariant::fromValue(&ctrl)}
        }));
        auto* window = qobject_cast<QQuickWindow*>(winObj.get());
        QVERIFY(window != nullptr);
        QCoreApplication::processEvents();
        QTest::qWait(30);

        auto findItem = [](QQuickItem* rootItem, const QString& name) -> QQuickItem* {
            std::function<QQuickItem*(QQuickItem*)> walk = [&](QQuickItem* item) -> QQuickItem* {
                if (!item) return nullptr;
                if (item->objectName() == name) return item;
                for (QQuickItem* child : item->childItems()) {
                    if (QQuickItem* found = walk(child)) return found;
                }
                return nullptr;
            };
            return walk(rootItem);
        };
        auto* rToggle = findItem(window->contentItem(), QStringLiteral("recipesLivePreviewToggle"));
        auto* bToggle = findItem(window->contentItem(), QStringLiteral("bundledLivePreviewToggle"));
        const QString r0 = ctrl.masterRecipes().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString b0 = ctrl.bundledLooks().at(0).toMap().value(QStringLiteral("id")).toString();
        auto* recipeRow = findItem(window->contentItem(), QStringLiteral("masterRecipeRow_%1").arg(r0));
        auto* bundledCard = findItem(window->contentItem(), QStringLiteral("bundledLookCard_%1").arg(b0));
        QVERIFY(rToggle && bToggle && recipeRow && bundledCard);

        QCOMPARE(rToggle->property("isOn").toBool(), true);
        QCOMPARE(bToggle->property("isOn").toBool(), true);
        QCOMPARE(QQmlProperty(rToggle, QStringLiteral("Accessible.name"), qmlContext(rToggle)).read().toString(),
                 ctrl.trKey(QStringLiteral("实时预览")));
        QCOMPARE(QQmlProperty(rToggle, QStringLiteral("Accessible.checked"), qmlContext(rToggle)).read().toBool(), true);
        QCOMPARE(QQmlProperty(bToggle, QStringLiteral("ToolTip.text"), qmlContext(bToggle)).read().toString(),
                 ctrl.trKey(QStringLiteral("用当前照片显示每种外观的效果")));

        QVERIFY(waitLookPreviewsSettled(ctrl));
        const qreal recipeHOn = recipeRow->implicitHeight();
        const qreal bundledHOn = bundledCard->implicitHeight();

        // 点大师配方标题行开关 -> 两处同步变关，卡片尺寸不跳动。
        QVERIFY(QMetaObject::invokeMethod(rToggle, "click"));
        QCoreApplication::processEvents();
        QCOMPARE(ctrl.lookPreviews()->livePreviewsEnabled(), false);
        QCOMPARE(rToggle->property("isOn").toBool(), false);
        QCOMPARE(bToggle->property("isOn").toBool(), false);
        QCOMPARE(QQmlProperty(bToggle, QStringLiteral("Accessible.checked"), qmlContext(bToggle)).read().toBool(), false);
        QCOMPARE(recipeRow->implicitHeight(), recipeHOn);
        QCOMPARE(bundledCard->implicitHeight(), bundledHOn);

        // 点内置外观标题行开关 -> 两处同步变开，卡片自动重新出图。
        QVERIFY(QMetaObject::invokeMethod(bToggle, "click"));
        QCoreApplication::processEvents();
        QCOMPARE(ctrl.lookPreviews()->livePreviewsEnabled(), true);
        QCOMPARE(rToggle->property("isOn").toBool(), true);
        QCOMPARE(bToggle->property("isOn").toBool(), true);
        QVERIFY(waitLookPreviewsSettled(ctrl));
        QVERIFY(ctrl.lookPreviews()->hasLiveImage(LookPreviewDomain::BundledLook, b0));
        window->close();
    }
};

QTEST_MAIN(LookPreviewsTests)
#include "look_previews_tests.moc"
