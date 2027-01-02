#include "Bridge/DevelopController.h"
#include "Bridge/Recipes/LookBrowserController.h"
#include "Bridge/Recipes/LookPreviewController.h"
#include "Bridge/Store/SharedEditStore.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <functional>
#include <memory>
#include <vector>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

using namespace rawlab;

namespace {

QString repoPath(const QString& rel) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT)).filePath(rel);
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

// 复刻 Mac Shared/RawLabKit/Models/BundledLook.swift 与 LookBrowser.swift 的规则，用于直接读共享目录比对每类个数。
FilmGroup macRuleGroup(const QString& id, bool isCustom) {
    if (isCustom) return FilmGroup::Other;
    if (id.startsWith(QStringLiteral("RawLab_look_")) ||
        id == QStringLiteral("EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65")) {
        return FilmGroup::Kodak;
    }
    if (id.startsWith(QStringLiteral("FLog2_to_")) ||
        id.startsWith(QStringLiteral("X100VI_FLog2_FGamut_to_"))) {
        return FilmGroup::Fuji;
    }
    return FilmGroup::Other;
}

}  // namespace

class LookBrowserTests final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    // 读取共享目录 Shared/BundledLooks/catalog.json，核对 Linux 每一类的个数和 Mac 规则完全一致。
    void testCategoryCountsMatchMacOnSharedCatalog() {
        QFile file(repoPath(QStringLiteral("Shared/BundledLooks/catalog.json")));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
        QVERIFY(doc.isArray());
        const QJsonArray arr = doc.array();
        QVERIFY(!arr.isEmpty());

        DevelopController ctrl;
        const auto catalogItems = LookBrowserController::buildItemsFromCatalog(ctrl.catalog().bundledLooks());
        QCOMPARE(static_cast<int>(catalogItems.size()), arr.size());

        int expectedAll = 0;
        int expectedFuji = 0;
        int expectedKodak = 0;
        int expectedOther = 0;
        for (const QJsonValue& val : arr) {
            const QJsonObject obj = val.toObject();
            const QString id = obj.value(QStringLiteral("id")).toString();
            const QString fileName = obj.value(QStringLiteral("fileName")).toString();
            const FilmGroup macGroup = macRuleGroup(id, false);
            QCOMPARE(LookBrowserController::classifyBuiltInFilmGroup(fileName), macGroup);
            ++expectedAll;
            if (macGroup == FilmGroup::Fuji) ++expectedFuji;
            else if (macGroup == FilmGroup::Kodak) ++expectedKodak;
            else ++expectedOther;
        }

        const QStringList emptyRecent;
        QCOMPARE(LookBrowserController::filterItemIds(catalogItems, LookBrowserCategory::All, {}, emptyRecent).size(), expectedAll);
        QCOMPARE(LookBrowserController::filterItemIds(catalogItems, LookBrowserCategory::Fuji, {}, emptyRecent).size(), expectedFuji);
        QCOMPARE(LookBrowserController::filterItemIds(catalogItems, LookBrowserCategory::Kodak, {}, emptyRecent).size(), expectedKodak);
        QCOMPARE(LookBrowserController::filterItemIds(catalogItems, LookBrowserCategory::Other, {}, emptyRecent).size(), expectedOther);
        QCOMPARE(LookBrowserController::filterItemIds(catalogItems, LookBrowserCategory::Custom, {}, emptyRecent).size(), 0);
        QCOMPARE(LookBrowserController::filterItemIds(catalogItems, LookBrowserCategory::Recent, {}, emptyRecent).size(), 0);

        // 含 Fuji / Kodak / Other / Custom / Recent 混合数据时也与 Mac 分类和顺序逐项一致。
        std::vector<LookBrowserItem> mixed = catalogItems;
        mixed.push_back(LookBrowserItem{
            QStringLiteral("fuji:PROVIA"),
            QStringLiteral("builtin:FLog2_to_PROVIA_65grid_V.1.00.cube"),
            QStringLiteral("PROVIA"),
            {QStringLiteral("富士标准")},
            LookBrowserController::classifyBuiltInFilmGroup(QStringLiteral("FLog2_to_PROVIA_65grid_V.1.00.cube")),
            false
        });
        mixed.push_back(LookBrowserItem{
            QStringLiteral("other:custom_built_in"),
            QStringLiteral("builtin:Neutral_Other.cube"),
            QStringLiteral("Été doux"),
            {QStringLiteral("夏日柔光")},
            LookBrowserController::classifyBuiltInFilmGroup(QStringLiteral("Neutral_Other.cube")),
            false
        });
        mixed.push_back(LookBrowserItem{
            QStringLiteral("managed:1"),
            QStringLiteral("managed:1"),
            QStringLiteral("我的胶片"),
            {QStringLiteral("My Custom Film")},
            FilmGroup::Other,
            true
        });

        QCOMPARE(LookBrowserController::filterItemIds(mixed, LookBrowserCategory::All, {}, emptyRecent).size(), expectedAll + 3);
        QCOMPARE(LookBrowserController::filterItemIds(mixed, LookBrowserCategory::Fuji, {}, emptyRecent), QStringList{QStringLiteral("fuji:PROVIA")});
        QCOMPARE(LookBrowserController::filterItemIds(mixed, LookBrowserCategory::Kodak, {}, emptyRecent).size(), expectedKodak);
        // 对齐 Mac：Other 包含 isCustom 的项（Mac LookBrowser.swift: case .other: return item.group == .other）。
        QCOMPARE(LookBrowserController::filterItemIds(mixed, LookBrowserCategory::Other, {}, emptyRecent),
                 (QStringList{QStringLiteral("other:custom_built_in"), QStringLiteral("managed:1")}));
        QCOMPARE(LookBrowserController::filterItemIds(mixed, LookBrowserCategory::Custom, {}, emptyRecent),
                 QStringList{QStringLiteral("managed:1")});
        const QStringList recentOrder = {
            QStringLiteral("managed:1"),
            QStringLiteral("missing_id"),
            QStringLiteral("builtin:FLog2_to_PROVIA_65grid_V.1.00.cube")
        };
        QCOMPARE(LookBrowserController::filterItemIds(mixed, LookBrowserCategory::Recent, {}, recentOrder),
                 (QStringList{QStringLiteral("managed:1"), QStringLiteral("fuji:PROVIA")}));
    }

    // 搜索中文名、英文名、别名、大小写不敏感、去变音符。
    void testSearchChineseEnglishAliasCaseAndDiacriticInsensitive() {
        DevelopController ctrl;
        const auto items = LookBrowserController::buildItemsFromCatalog(ctrl.catalog().bundledLooks());

        // 英文名（大小写不敏感）
        const QStringList portra = LookBrowserController::filterItemIds(items, LookBrowserCategory::All, QStringLiteral("pOrTrA"), {});
        QCOMPARE(portra.size(), 3);
        QVERIFY(portra.contains(QStringLiteral("RawLab_look_portra_160_sRGB_v1")));
        QVERIFY(portra.contains(QStringLiteral("RawLab_look_portra_400_sRGB_v1")));
        QVERIFY(portra.contains(QStringLiteral("RawLab_look_portra_800_sRGB_v1")));

        // 现有别名（无连字符 trix / tmax、目录原名 phuket / extracolor）
        const QStringList trix = LookBrowserController::filterItemIds(items, LookBrowserCategory::All, QStringLiteral("TRIX"), {});
        QCOMPARE(trix, QStringList{QStringLiteral("RawLab_look_trix_400_sRGB_v1")});
        const QStringList phuket = LookBrowserController::filterItemIds(items, LookBrowserCategory::All, QStringLiteral("phuket"), {});
        QCOMPARE(phuket, QStringList{QStringLiteral("EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65")});
        const QStringList extra = LookBrowserController::filterItemIds(items, LookBrowserCategory::All, QStringLiteral("extracolor"), {});
        QCOMPARE(extra, QStringList{QStringLiteral("RawLab_look_elite_extracolor_100_sRGB_v1")});

        // 中文名 + 英文名 + 别名 + 变音符混合目录
        std::vector<LookBrowserItem> i18nItems = {
            {QStringLiteral("zh1"), QStringLiteral("zh1"), QStringLiteral("清透人像"), {QStringLiteral("Clean Portrait"), QStringLiteral("日系清新")}, FilmGroup::Other, false},
            {QStringLiteral("fr1"), QStringLiteral("fr1"), QStringLiteral("Été doux"), {QStringLiteral("夏日")}, FilmGroup::Fuji, false},
        };
        QCOMPARE(LookBrowserController::filterItemIds(i18nItems, LookBrowserCategory::All, QStringLiteral("清透"), {}), QStringList{QStringLiteral("zh1")});
        QCOMPARE(LookBrowserController::filterItemIds(i18nItems, LookBrowserCategory::All, QStringLiteral("clean portrait"), {}), QStringList{QStringLiteral("zh1")});
        QCOMPARE(LookBrowserController::filterItemIds(i18nItems, LookBrowserCategory::All, QStringLiteral("日系清新"), {}), QStringList{QStringLiteral("zh1")});
        QCOMPARE(LookBrowserController::filterItemIds(i18nItems, LookBrowserCategory::All, QStringLiteral(" ETE "), {}), QStringList{QStringLiteral("fr1")});
        QCOMPARE(LookBrowserController::filterItemIds(i18nItems, LookBrowserCategory::All, QStringLiteral("不存在的外观"), {}), QStringList{});
    }

    // UI 联调：下拉顺序与文案、搜索与空状态“清除搜索”、大师配方保持不过滤、停止输入后才算可见预览、换照保留、重启回全部。
    void testLooksPanelUiSearchDebouncePhotoSwitchAndRestart() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dng1 = tmp.filePath(QStringLiteral("p1.dng"));
        const QString dng2 = tmp.filePath(QStringLiteral("p2.dng"));
        QVERIFY(QFile::copy(repoPath(QStringLiteral("lutools/tests/fixtures/bayer-demosaic.dng")), dng1));
        QVERIFY(QFile::copy(repoPath(QStringLiteral("lutools/tests/fixtures/bayer-demosaic.dng")), dng2));

        QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
        const QString dataDir = tmp.filePath(QStringLiteral("data"));
        DevelopController ctrl;
        ctrl.setDataDir(dataDir);
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(200);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.lookPreviews()->setRefreshDebounceMs(160);
        ctrl.lookPreviews()->setNeighborPadding(0);
        ctrl.lookPreviews()->setLivePreviewsEnabled(false);
        ctrl.openFile(dng1);
        QVERIFY(waitSettled(ctrl));

        QQmlEngine engine;
        QQmlComponent comp(&engine);
        comp.setData(
            "import QtQuick\nimport QtQuick.Controls\nimport RawLabLinux\nWindow {\n"
            "  id: win\n"
            "  width: 304; height: 520; visible: true\n"
            "  required property var controller\n"
            "  ScrollView {\n"
            "    id: scroller\n"
            "    x: 10; y: 0; width: 284; height: win.height\n"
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
            QUrl(QStringLiteral("qrc:/test_look_browser_panel.qml"))
        );
        QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
        std::unique_ptr<QObject> winObj(comp.createWithInitialProperties({
            {QStringLiteral("controller"), QVariant::fromValue(&ctrl)}
        }));
        auto* window = qobject_cast<QQuickWindow*>(winObj.get());
        QVERIFY(window != nullptr);
        window->requestActivate();
        QTest::qWait(50);

        QQuickItem* rootItem = window->contentItem();
        auto* catCombo = findByName(rootItem, QStringLiteral("lookCategoryCombo"));
        auto* searchField = findByName(rootItem, QStringLiteral("lookSearchField"));
        auto* emptyState = findByName(rootItem, QStringLiteral("looksEmptyState"));
        auto* emptyBtn = findByName(rootItem, QStringLiteral("looksEmptyResetButton"));
        auto* neutralBtn = findByName(rootItem, QStringLiteral("neutralLookButton"));
        QVERIFY(catCombo && searchField && emptyState && emptyBtn && neutralBtn);

        // 1. 分类次序与文字照 Mac。
        const QStringList expectedTitles = {
            ctrl.trKey(QStringLiteral("全部外观")),
            ctrl.trKey(QStringLiteral("Fuji")),
            ctrl.trKey(QStringLiteral("Kodak")),
            ctrl.trKey(QStringLiteral("其他")),
            ctrl.trKey(QStringLiteral("用户外观")),
            ctrl.trKey(QStringLiteral("最近使用")),
        };
        QCOMPARE(catCombo->property("model").toStringList(), expectedTitles);
        QCOMPARE(catCombo->property("currentIndex").toInt(), 0);
        QVERIFY(neutralBtn->isVisible());

        // 2. 开启实时预览并在连续敲字期间验证防抖：输入中途不立刻派发重算，停下后只给匹配的可见项出图。
        ctrl.lookPreviews()->setLivePreviewsEnabled(true);
        ctrl.lookPreviews()->clearForMemoryPressure();
        const uint64_t dispatchesBefore = ctrl.lookPreviews()->renderDispatchCount();

        searchField->forceActiveFocus();
        QCoreApplication::processEvents();
        for (const QChar ch : QStringLiteral("portra")) {
            QTest::keyClick(window, ch.toLatin1());
            QTest::qWait(25);
        }
        // 刚刚打完字还在 160ms 防抖窗口内：不得每敲一个字就重算一遍。
        QCOMPARE(ctrl.lookPreviews()->renderDispatchCount(), dispatchesBefore);
        QCOMPARE(ctrl.lookBrowser()->filteredBundledLookIds().size(), 3);
        QVERIFY(!neutralBtn->isVisible());

        // 大师配方保持独立，不被胶片搜索过滤。
        const QString r0 = ctrl.masterRecipes().at(0).toMap().value(QStringLiteral("id")).toString();
        auto* r0Btn = findByName(rootItem, QStringLiteral("masterRecipeRow_%1").arg(r0));
        QVERIFY(r0Btn != nullptr && r0Btn->isVisible());

        // 停止输入超过防抖时间后，只为匹配的 Portra 可见项出图，非匹配的 EKTAR 不出图。
        QTest::qWait(220);
        QVERIFY(waitLookPreviewsSettled(ctrl));
        QVERIFY(ctrl.lookPreviews()->hasLiveImage(LookPreviewDomain::BundledLook, QStringLiteral("RawLab_look_portra_400_sRGB_v1")));
        QVERIFY(!ctrl.lookPreviews()->hasLiveImage(LookPreviewDomain::BundledLook, QStringLiteral("EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65")));

        // 3. 无结果时显示空状态文案和“清除搜索”，点击后恢复全部列表。
        ctrl.lookBrowser()->setSearchQuery(QStringLiteral("zz_nonexistent_look"));
        QCoreApplication::processEvents();
        QTest::qWait(30);
        QVERIFY(emptyState->isVisible());
        QCOMPARE(emptyBtn->property("text").toString(), ctrl.trKey(QStringLiteral("清除搜索")));
        QVERIFY(QMetaObject::invokeMethod(emptyBtn, "click"));
        QCoreApplication::processEvents();
        QVERIFY(!emptyState->isVisible());
        QCOMPARE(ctrl.lookBrowser()->searchQuery(), QString());
        QVERIFY(neutralBtn->isVisible());

        // 4. 换照片后保留筛选和搜索，且不新建 recent-looks.json。
        ctrl.lookBrowser()->setCategory(QStringLiteral("kodak"));
        ctrl.lookBrowser()->setSearchQuery(QStringLiteral("trix"));
        ctrl.applyBundledLook(QStringLiteral("RawLab_look_trix_400_sRGB_v1"));
        QVERIFY(!QFileInfo::exists(QDir(dataDir).filePath(QStringLiteral("recent-looks.json"))));
        ctrl.openFile(dng2);
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(ctrl.lookBrowser()->category(), QStringLiteral("kodak"));
        QCOMPARE(ctrl.lookBrowser()->searchQuery(), QStringLiteral("trix"));

        // 5. 重新打开应用（新控制器）后回到“全部”。
        DevelopController freshCtrl;
        freshCtrl.setDataDir(dataDir);
        QCOMPARE(freshCtrl.lookBrowser()->category(), QStringLiteral("all"));
        QCOMPARE(freshCtrl.lookBrowser()->searchQuery(), QString());

        window->close();
        SharedEditStore::releaseForDataDir(dataDir);
    }

    // 右边栏由宽变窄（窗口窄于 1180）或面板里出现长说明时，外观面板要跟着栏宽走，不能把内容撑到栏外。
    void testLooksPanelFollowsTheDockWidth() {
        QTemporaryDir tmp;
        const QString dataDir = tmp.filePath(QStringLiteral("data"));
        DevelopController ctrl;
        ctrl.setDataDir(dataDir);
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setAutoSaveTimerEnabled(false);

        QQmlEngine engine;
        QQmlComponent comp(&engine);
        comp.setData(
            "import QtQuick\nimport QtQuick.Layouts\nimport RawLabLinux\nWindow {\n"
            "  id: win\n"
            "  width: 600; height: 520; visible: true\n"
            "  required property var controller\n"
            "  ColumnLayout {\n"
            "    objectName: \"dock\"\n"
            "    width: 284\n"
            "    LooksPanel { Layout.fillWidth: true; panelActive: true; controller: win.controller }\n"
            "    Text { objectName: \"longNote\"; Layout.fillWidth: true; visible: false; wrapMode: Text.WordWrap; text: \"long words \".repeat(20) }\n"
            "  }\n"
            "}\n",
            QUrl(QStringLiteral("qrc:/test_look_browser_dock_width.qml"))
        );
        QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
        std::unique_ptr<QObject> winObj(comp.createWithInitialProperties({
            {QStringLiteral("controller"), QVariant::fromValue(&ctrl)}
        }));
        auto* window = qobject_cast<QQuickWindow*>(winObj.get());
        QVERIFY(window != nullptr);
        auto* dock = findByName(window->contentItem(), QStringLiteral("dock"));
        auto* panel = findByName(window->contentItem(), QStringLiteral("looksPanel"));
        auto* grid = findByName(window->contentItem(), QStringLiteral("bundledLooksGrid"));
        QVERIFY(dock && panel && grid);
        QTRY_COMPARE(panel->width(), 284.0);

        for (const double width : {260.0, 420.0, 284.0}) {
            dock->setWidth(width);
            QTRY_COMPARE(panel->width(), width);
            QTRY_VERIFY2(grid->childrenRect().right() <= width, qPrintable(QString::number(grid->childrenRect().right())));
        }

        window->close();
        SharedEditStore::releaseForDataDir(dataDir);
    }
};

QTEST_MAIN(LookBrowserTests)
#include "look_browser_tests.moc"
