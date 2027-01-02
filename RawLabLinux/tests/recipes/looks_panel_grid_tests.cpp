#include "Bridge/DevelopController.h"
#include "Bridge/Recipes/LookPreviewController.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

using namespace rawlab;

namespace {

QString fixturePath(const QString& rel) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT)).filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(rel));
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

QQuickItem* findByName(QQuickItem* rootItem, const QString& name) {
    std::function<QQuickItem*(QQuickItem*)> walk = [&](QQuickItem* item) -> QQuickItem* {
        if (!item) return nullptr;
        if (item->objectName() == name) return item;
        for (QQuickItem* child : item->childItems()) {
            if (QQuickItem* found = walk(child)) return found;
        }
        return nullptr;
    };
    return walk(rootItem);
}

QQuickItem* findFirstChildOfClass(QQuickItem* rootItem, const char* classSubstr) {
    std::function<QQuickItem*(QQuickItem*)> walk = [&](QQuickItem* item) -> QQuickItem* {
        if (!item) return nullptr;
        if (QString::fromLatin1(item->metaObject()->className()).contains(QLatin1StringView(classSubstr))) {
            return item;
        }
        for (QQuickItem* child : item->childItems()) {
            if (QQuickItem* found = walk(child)) return found;
        }
        return nullptr;
    };
    return walk(rootItem);
}

}  // namespace

class LooksPanelGridTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    // 验证胶片与大师配方三列网格、去外框、中性/无配方首格、同行等高顶端对齐、280..360 宽度适配与可视区裁剪。
    void testThreeColumnBorderlessGridAndVisibility() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dng = tmp.filePath(QStringLiteral("grid.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), dng));

        DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(240);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.lookPreviews()->setRefreshDebounceMs(10);
        ctrl.lookPreviews()->setNeighborPadding(0);
        ctrl.openFile(dng);
        QVERIFY(waitSettled(ctrl));

        const QString r0 = ctrl.masterRecipes().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString r1 = ctrl.masterRecipes().at(1).toMap().value(QStringLiteral("id")).toString();
        const QString r2 = ctrl.masterRecipes().at(2).toMap().value(QStringLiteral("id")).toString();
        const QString b0 = ctrl.bundledLooks().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString b1 = ctrl.bundledLooks().at(1).toMap().value(QStringLiteral("id")).toString();
        const QString b2 = ctrl.bundledLooks().at(2).toMap().value(QStringLiteral("id")).toString();
        const QString bLast = ctrl.bundledLooks().last().toMap().value(QStringLiteral("id")).toString();

        QQmlEngine engine;
        QQmlComponent comp(&engine);
        comp.setData(
            "import QtQuick\nimport QtQuick.Controls\nimport RawLabLinux\nWindow {\n"
            "  id: win\n"
            "  width: 304; height: 420; visible: true\n"
            "  property int panelWidth: 284\n"
            "  required property var controller\n"
            "  ScrollView {\n"
            "    id: scroller\n"
            "    objectName: \"testScroller\"\n"
            "    x: 10; y: 0; width: win.panelWidth; height: win.height\n"
            "    contentWidth: availableWidth\n"
            "    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff\n"
            "    LooksPanel {\n"
            "      id: panel\n"
            "      width: scroller.availableWidth\n"
            "      panelActive: true\n"
            "      scrollViewport: scroller\n"
            "      controller: win.controller\n"
            "    }\n"
            "  }\n"
            "}\n",
            QUrl(QStringLiteral("qrc:/test_looks_grid.qml"))
        );
        QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
        std::unique_ptr<QObject> winObj(comp.createWithInitialProperties({
            {QStringLiteral("controller"), QVariant::fromValue(&ctrl)}
        }));
        auto* window = qobject_cast<QQuickWindow*>(winObj.get());
        QVERIFY(window != nullptr);
        QCoreApplication::processEvents();
        QTest::qWait(50);

        QQuickItem* rootItem = window->contentItem();
        auto* filmHeader = findByName(rootItem, QStringLiteral("filmSectionHeaderButton"));
        auto* neutralBtn = findByName(rootItem, QStringLiteral("neutralLookButton"));
        auto* b0Btn = findByName(rootItem, QStringLiteral("bundledLookCard_%1").arg(b0));
        auto* b1Btn = findByName(rootItem, QStringLiteral("bundledLookCard_%1").arg(b1));
        auto* b2Btn = findByName(rootItem, QStringLiteral("bundledLookCard_%1").arg(b2));
        auto* noRecipeBtn = findByName(rootItem, QStringLiteral("noMasterRecipeButton"));
        auto* r0Btn = findByName(rootItem, QStringLiteral("masterRecipeRow_%1").arg(r0));
        auto* r1Btn = findByName(rootItem, QStringLiteral("masterRecipeRow_%1").arg(r1));
        auto* r2Btn = findByName(rootItem, QStringLiteral("masterRecipeRow_%1").arg(r2));
        auto* scroller = findByName(rootItem, QStringLiteral("testScroller"));
        QVERIFY(filmHeader && neutralBtn && b0Btn && b1Btn && b2Btn && noRecipeBtn && r0Btn && r1Btn && r2Btn && scroller);

        // 1. 分区标题已改为“胶片”。
        auto* headerText = findFirstChildOfClass(filmHeader, "QQuickText");
        QVERIFY(headerText != nullptr);
        QCOMPARE(headerText->property("text").toString(), ctrl.trKey(QStringLiteral("胶片")));

        // 2. 大师配方与胶片在 280..360 面板宽度下均为三个一排、不重叠、同排等高且顶端对齐。
        for (const int inspectorWidth : {280, 304, 360}) {
            window->setProperty("panelWidth", inspectorWidth - 20);
            QCoreApplication::processEvents();
            QTest::qWait(40);

            // 大师配方：第一格“无配方”，后接 r0、r1 同排，r2 换行到第二排第一列。
            QVERIFY(std::abs(noRecipeBtn->y() - r0Btn->y()) < 1.0);
            QVERIFY(std::abs(r0Btn->y() - r1Btn->y()) < 1.0);
            QVERIFY(noRecipeBtn->x() + noRecipeBtn->width() <= r0Btn->x() + 0.5);
            QVERIFY(r0Btn->x() + r0Btn->width() <= r1Btn->x() + 0.5);
            QVERIFY(r2Btn->y() >= noRecipeBtn->y() + noRecipeBtn->height());
            QVERIFY(std::abs(r2Btn->x() - noRecipeBtn->x()) < 1.0);
            QVERIFY(std::abs(noRecipeBtn->height() - r0Btn->height()) < 1.0);
            QVERIFY(std::abs(r0Btn->height() - r1Btn->height()) < 1.0);

            // 胶片：第一格“中性”，后接 b0、b1 同排，b2 换行到第二排第一列。
            QVERIFY(std::abs(neutralBtn->y() - b0Btn->y()) < 1.0);
            QVERIFY(std::abs(b0Btn->y() - b1Btn->y()) < 1.0);
            QVERIFY(neutralBtn->x() + neutralBtn->width() <= b0Btn->x() + 0.5);
            QVERIFY(b0Btn->x() + b0Btn->width() <= b1Btn->x() + 0.5);
            QVERIFY(b2Btn->y() >= neutralBtn->y() + neutralBtn->height());
            QVERIFY(std::abs(b2Btn->x() - neutralBtn->x()) < 1.0);
            QVERIFY(std::abs(neutralBtn->height() - b0Btn->height()) < 1.0);
            QVERIFY(std::abs(b0Btn->height() - b1Btn->height()) < 1.0);
        }

        // 3. 未选中格子无边框无底色，选中格子有黄色圆角边框与暗黄底色。
        auto bgOf = [](QQuickItem* btn) -> QQuickItem* {
            return btn ? btn->property("background").value<QQuickItem*>() : nullptr;
        };
        QQuickItem* neutralBg = bgOf(neutralBtn);
        QQuickItem* b0Bg = bgOf(b0Btn);
        QQuickItem* noRecipeBg = bgOf(noRecipeBtn);
        QQuickItem* r0Bg = bgOf(r0Btn);
        QVERIFY(neutralBg && b0Bg && noRecipeBg && r0Bg);

        QCOMPARE(neutralBg->property("border").value<QObject*>()->property("width").toInt(), 1);
        QCOMPARE(b0Bg->property("border").value<QObject*>()->property("width").toInt(), 0);
        QCOMPARE(b0Bg->property("color").value<QColor>().alpha(), 0);
        QCOMPARE(noRecipeBg->property("border").value<QObject*>()->property("width").toInt(), 1);
        QCOMPARE(r0Bg->property("border").value<QObject*>()->property("width").toInt(), 0);
        QCOMPARE(r0Bg->property("color").value<QColor>().alpha(), 0);

        // 点击 r0 选中大师配方，再点“无配方”恢复中性。
        QVERIFY(QMetaObject::invokeMethod(r0Btn, "click"));
        QCoreApplication::processEvents();
        QCOMPARE(ctrl.lookKind(), QStringLiteral("recipe"));
        QCOMPARE(r0Bg->property("border").value<QObject*>()->property("width").toInt(), 1);
        QCOMPARE(noRecipeBg->property("border").value<QObject*>()->property("width").toInt(), 0);

        QVERIFY(QMetaObject::invokeMethod(noRecipeBtn, "click"));
        QCoreApplication::processEvents();
        QCOMPARE(ctrl.lookKind(), QStringLiteral("neutral"));
        QCOMPARE(noRecipeBg->property("border").value<QObject*>()->property("width").toInt(), 1);

        // 4. 按 Mac 顺序胶片排在大师配方之前；420px 视口顶部胶片（中性、b0）可见并出图，视口外末尾胶片 bLast 与下方大师配方 r0 不提前渲染。
        QVERIFY(neutralBtn->mapToItem(rootItem, QPointF(0, 0)).y() < r0Btn->mapToItem(rootItem, QPointF(0, 0)).y());
        QVERIFY(waitLookPreviewsSettled(ctrl));
        QVERIFY(ctrl.lookPreviews()->hasLiveImage(LookPreviewDomain::BundledLook, LookPreviewPlan::kNeutralBundledLookId));
        QVERIFY(ctrl.lookPreviews()->hasLiveImage(LookPreviewDomain::BundledLook, b0));
        QVERIFY(!ctrl.lookPreviews()->hasLiveImage(LookPreviewDomain::BundledLook, bLast));
        QVERIFY(!ctrl.lookPreviews()->hasLiveImage(LookPreviewDomain::MasterRecipe, r0));

        // 滚到大师配方区域顶部：r0 进入视口并出实时小图。
        auto* flick = qobject_cast<QQuickItem*>(scroller->property("contentItem").value<QObject*>());
        QVERIFY(flick != nullptr);
        const QPointF r0InContent = r0Btn->mapToItem(flick, QPointF(0, 0));
        flick->setProperty("contentY", std::max(0.0, r0InContent.y() - 40.0));
        QCoreApplication::processEvents();
        QTest::qWait(50);
        QVERIFY(waitLookPreviewsSettled(ctrl));
        QVERIFY(ctrl.lookPreviews()->hasLiveImage(LookPreviewDomain::MasterRecipe, r0));
        QVERIFY(!ctrl.lookPreviews()->hasLiveImage(LookPreviewDomain::BundledLook, bLast));

        // 关掉实时预览后，胶片盒静态小图居中且不拉满整个 4:3 框体。
        ctrl.lookPreviews()->setLivePreviewsEnabled(false);
        QCoreApplication::processEvents();
        QTest::qWait(30);
        auto* b0Artwork = findFirstChildOfClass(b0Btn, "QQuickImage");
        auto* b0Live = findByName(b0Btn, QStringLiteral("bundledLookLivePreview_%1").arg(b0));
        QVERIFY(b0Artwork && b0Live);
        QVERIFY(b0Artwork->isVisible());
        QVERIFY(b0Artwork->width() <= 46.5);
        QVERIFY(b0Artwork->width() < b0Live->width() - 10.0);

        window->close();
    }
};

QTEST_MAIN(LooksPanelGridTests)
#include "looks_panel_grid_tests.moc"
