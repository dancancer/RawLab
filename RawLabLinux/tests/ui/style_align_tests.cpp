#include "Bridge/DevelopController.h"
#include "Bridge/LocalTools/LocalToolsController.h"
#include "Bridge/Store/PhotoIdentityController.h"
#include "Bridge/Store/SharedEditStore.h"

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
#include <QTemporaryDir>
#include <QTest>

#include <cmath>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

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

QString createFixtureImage(const QDir& dir, const QString& name) {
    QImage img(160, 120, QImage::Format_RGB888);
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            img.setPixelColor(x, y, QColor((x * 255) / 160, (y * 255) / 120, 128));
        }
    }
    const QString path = dir.filePath(name);
    return img.save(path) ? path : QString();
}

}  // namespace

class StyleAlignTests final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    void testChromeTabsLocalMutualExclusionAndParameterRow() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString photoDir = tempDir.filePath(QStringLiteral("sample-folder"));
        QVERIFY(QDir().mkpath(photoDir));
        const QString photoPath = createFixtureImage(QDir(photoDir), QStringLiteral("shot01.png"));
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

        auto* ctrl = window->property("controller").value<rawlab::DevelopController*>();
        auto* dock = window->property("inspectorDock").value<QQuickItem*>();
        QVERIFY(ctrl != nullptr && dock != nullptr);
        ctrl->setDataDir(tempDir.filePath(QStringLiteral("data")));
        ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl->setPreviewLongEdge(320);
        ctrl->setAutoSaveTimerEnabled(false);
        ctrl->openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u, 15000);

        // 1. 7 Mac-ordered tabs (effects before detail, local replacing masks+heal, geometry)
        const QStringList expectedTabs = {
            QStringLiteral("inspectorTab_looks"),
            QStringLiteral("inspectorTab_light"),
            QStringLiteral("inspectorTab_color"),
            QStringLiteral("inspectorTab_effects"),
            QStringLiteral("inspectorTab_detail"),
            QStringLiteral("inspectorTab_local"),
            QStringLiteral("inspectorTab_geometry"),
        };
        for (const QString& tabName : expectedTabs) {
            QVERIFY2(findItem(dock, tabName) != nullptr, qPrintable(tabName));
        }
        QVERIFY(findItem(dock, QStringLiteral("inspectorTab_masks")) == nullptr);
        QVERIFY(findItem(dock, QStringLiteral("inspectorTab_heal")) == nullptr);

        // 2. Local tab mutual exclusion + activeGroup compatibility ("masks" / "heal")
        dock->setProperty("activeGroup", QStringLiteral("masks"));
        QTRY_COMPARE(ctrl->localTools()->activeTool(), static_cast<int>(rawlab::LocalToolsController::ToolLocalMasks));
        auto* masksPanel = findItem(dock, QStringLiteral("localMasksPanel"));
        auto* healPanel = findItem(dock, QStringLiteral("spotHealPanel"));
        QVERIFY(masksPanel != nullptr && healPanel != nullptr);
        QVERIFY(masksPanel->isVisible());
        QVERIFY(!healPanel->isVisible());

        // Clicking spotHealSectionHeader switches to heal and collapses masks
        auto* healHeader = findItem(dock, QStringLiteral("spotHealSectionHeader"));
        QVERIFY(healHeader != nullptr);
        QMetaObject::invokeMethod(healHeader, "click");
        QTRY_COMPARE(dock->property("activeGroup").toString(), QStringLiteral("heal"));
        QCOMPARE(ctrl->localTools()->activeTool(), static_cast<int>(rawlab::LocalToolsController::ToolSpotHeal));
        QVERIFY(!masksPanel->isVisible());
        QVERIFY(healPanel->isVisible());

        // Clicking spotHealSectionHeader again collapses both and deactivates tool
        QMetaObject::invokeMethod(healHeader, "click");
        QTRY_COMPARE(dock->property("activeGroup").toString(), QStringLiteral("local"));
        QCOMPARE(ctrl->localTools()->activeTool(), static_cast<int>(rawlab::LocalToolsController::ToolNone));
        QVERIFY(!masksPanel->isVisible());
        QVERIFY(!healPanel->isVisible());

        // 3. Light panel sections (曝光 / 明暗 with 白场&黑场 / 曲线 containing 色调曲线)
        dock->setProperty("activeGroup", QStringLiteral("light"));
        QTest::qWait(80);
        QVERIFY(findItem(dock, QStringLiteral("lightExposureSectionHeader")) != nullptr);
        QVERIFY(findItem(dock, QStringLiteral("lightTonesSectionHeader")) != nullptr);
        QVERIFY(findItem(dock, QStringLiteral("lightCurveSectionHeader")) != nullptr);
        auto* whiteRow = findItem(dock, QStringLiteral("whitePointSliderRow"));
        auto* blackRow = findItem(dock, QStringLiteral("blackPointSliderRow"));
        QVERIFY(whiteRow != nullptr && blackRow != nullptr);
        QCOMPARE(whiteRow->property("label").toString(), ctrl->trKey(QStringLiteral("白场")));
        QCOMPARE(blackRow->property("label").toString(), ctrl->trKey(QStringLiteral("黑场")));

        // 4. ParameterRow contract: white label even when modified, yellow value, external gray unit, origin dot
        auto* expRow = findItem(dock, QStringLiteral("exposureSliderRow"));
        QVERIFY(expRow != nullptr);
        auto* labelItem = findItem(expRow, QStringLiteral("parameterRowLabel"));
        auto* valueItem = findItem(expRow, QStringLiteral("parameterRowValueText"));
        auto* unitItem = findItem(expRow, QStringLiteral("parameterRowUnitText"));
        auto* originDot = findItem(expRow, QStringLiteral("parameterRowOriginDot"));
        QVERIFY(labelItem != nullptr && valueItem != nullptr && unitItem != nullptr && originDot != nullptr);
        QCOMPARE(unitItem->property("text").toString(), QStringLiteral("EV"));
        QVERIFY(!valueItem->property("text").toString().contains(QStringLiteral("EV")));

        ctrl->setExposureEv(0.75, false);
        QTRY_VERIFY(std::abs(ctrl->exposureEv() - 0.75) < 1e-4);
        QCOMPARE(labelItem->property("color").value<QColor>(), QColor(QStringLiteral("#eeeef2")));
        QCOMPARE(valueItem->property("color").value<QColor>(), QColor(QStringLiteral("#f2ce48")));

        // 5. Histogram header & clipping summary + icon-only footer button
        QVERIFY(findItem(dock, QStringLiteral("clippingWarningToggle")) != nullptr);
        QVERIFY(findItem(dock, QStringLiteral("histogramClippingSummary")) != nullptr);
        auto* procBtn = findItem(dock, QStringLiteral("processingSettingsButton"));
        QVERIFY(procBtn != nullptr);
        QVERIFY(procBtn->width() <= 36.0);

        // 6. LibraryDock folder basename & photo count + StatusBar preview summary & zoom
        auto* folderLbl = findItem(window, QStringLiteral("libraryFolderNameLabel"));
        auto* countLbl = findItem(window, QStringLiteral("libraryPhotoCountLabel"));
        auto* statusPreview = findItem(window, QStringLiteral("statusPreviewSummary"));
        auto* statusFileName = findItem(window, QStringLiteral("statusFileNameLabel"));
        QVERIFY(folderLbl != nullptr && countLbl != nullptr && statusPreview != nullptr && statusFileName != nullptr);
        QCOMPARE(folderLbl->property("text").toString(), QStringLiteral("sample-folder"));
        QVERIFY(countLbl->property("text").toString().contains(QStringLiteral("1")));
        QVERIFY(statusFileName->property("text").toString().contains(QStringLiteral("shot01.png")));
        QVERIFY(ctrl->fitMode());
        QVERIFY(!statusPreview->property("text").toString().contains(QStringLiteral("100%")));
        ctrl->setActualSize();
        QTRY_VERIFY(!ctrl->fitMode());
        QTRY_VERIFY(statusPreview->property("text").toString().contains(QStringLiteral("100%")));
        ctrl->toggleFitActual();
        QTRY_VERIFY(ctrl->fitMode());
        QTRY_VERIFY(!statusPreview->property("text").toString().contains(QStringLiteral("100%")));
    }

    void testNarrow280pxLayoutAcrossLocales_data() {
        QTest::addColumn<QString>("locale");
        QTest::newRow("zh-Hans") << QStringLiteral("zh_CN");
        QTest::newRow("en") << QStringLiteral("en_US");
        QTest::newRow("de") << QStringLiteral("de_DE");
        QTest::newRow("fr") << QStringLiteral("fr_FR");
        QTest::newRow("ja") << QStringLiteral("ja_JP");
        QTest::newRow("es") << QStringLiteral("es_ES");
    }

    void testNarrow280pxLayoutAcrossLocales() {
        QFETCH(QString, locale);
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString photoPath = createFixtureImage(QDir(tempDir.path()), QStringLiteral("shot.png"));
        QVERIFY(!photoPath.isEmpty());

        QLocale::setDefault(QLocale(locale));
        QQmlApplicationEngine engine;
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        window->resize(1280, 860);
        window->setProperty("inspectorWidth", 280);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window, 5000));

        auto* ctrl = window->property("controller").value<rawlab::DevelopController*>();
        auto* dock = window->property("inspectorDock").value<QQuickItem*>();
        QVERIFY(ctrl != nullptr && dock != nullptr);
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        // 预先放入损坏的编辑库，验证 StoreRecoveryBanner 在 6 种语言下均正常展示且不超出右边界。
        QVERIFY(QDir().mkpath(QDir(dataDir).filePath(QStringLiteral("Edits"))));
        {
            QFile corrupt(QDir(dataDir).filePath(QStringLiteral("Edits/edits.db")));
            QVERIFY(corrupt.open(QIODevice::WriteOnly | QIODevice::Truncate));
            corrupt.write("NOT_A_VALID_SQLITE_DATABASE_HEADER_AT_ALL");
        }
        ctrl->setDataDir(dataDir);
        ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl->setPreviewLongEdge(320);
        ctrl->openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u, 15000);
        QTest::qWait(80);

        const QStringList tabs = {
            QStringLiteral("inspectorTab_looks"), QStringLiteral("inspectorTab_light"),
            QStringLiteral("inspectorTab_color"), QStringLiteral("inspectorTab_effects"),
            QStringLiteral("inspectorTab_detail"), QStringLiteral("inspectorTab_local"),
            QStringLiteral("inspectorTab_geometry"),
        };
        QVector<QRectF> tabRects;
        for (const QString& t : tabs) {
            auto* btn = findItem(dock, t);
            QVERIFY(btn != nullptr);
            const QPointF p = btn->mapToItem(dock, QPointF(0, 0));
            const QRectF r(p.x(), p.y(), btn->width(), btn->height());
            QVERIFY2(r.width() > 24.0 && r.right() <= dock->width() + 1.0,
                     qPrintable(QStringLiteral("%1 overflow in %2: right=%3 dockW=%4").arg(t, locale).arg(r.right()).arg(dock->width())));
            for (const QRectF& prev : tabRects) {
                QVERIFY2(!r.intersects(prev.adjusted(1, 1, -1, -1)),
                         qPrintable(QStringLiteral("Tab overlap in %1").arg(locale)));
            }
            tabRects.push_back(r);
        }

        // 检查最窄 280px 调整栏下外观面板（下拉、搜索框、空状态）与光线面板数字框在 6 种语言下均不超出右边界且不截断。
        auto checkDockPanelNoOverflow = [&](const QString& group, const QString& panelName) {
            dock->setProperty("activeGroup", group);
            QTest::qWait(40);
            auto* panel = findItem(dock, panelName);
            QVERIFY2(panel != nullptr && panel->isVisible(), qPrintable(panelName));
            const qreal dockRight = dock->mapToScene(QPointF(dock->width(), 0)).x();
            std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
                if (!item || !item->isVisible()) return;
                if (item->width() > 0.5 && item->height() > 0.5 && !item->inherits("QQuickFlickable")) {
                    const qreal right = item->mapToScene(QPointF(item->width(), 0)).x();
                    QVERIFY2(right <= dockRight + 2.5,
                             qPrintable(QStringLiteral("%1[%2] child %3 overflows dock (%4 > %5)")
                                            .arg(panelName, locale,
                                                 item->objectName().isEmpty() ? QString::fromLatin1(item->metaObject()->className()) : item->objectName())
                                            .arg(right, 0, 'f', 1).arg(dockRight, 0, 'f', 1)));
                }
                if (!item->clip()) {
                    for (QQuickItem* child : item->childItems()) walk(child);
                }
            };
            walk(panel);
        };
        checkDockPanelNoOverflow(QStringLiteral("looks"), QStringLiteral("looksPanel"));
        // 切到最长分类项（德文 “Zuletzt verwendet”）检查下拉显示文本不截断。
        ctrl->lookBrowser()->setCategory(QStringLiteral("recent"));
        QTest::qWait(30);
        auto* catCombo = findItem(dock, QStringLiteral("lookCategoryCombo"));
        auto* searchField = findItem(dock, QStringLiteral("lookSearchField"));
        QVERIFY(catCombo != nullptr && searchField != nullptr);
        if (auto* comboText = catCombo->property("contentItem").value<QQuickItem*>()) {
            QVERIFY2(!comboText->property("truncated").toBool(),
                     qPrintable(QStringLiteral("lookCategoryCombo truncated in %1: %2")
                                    .arg(locale, comboText->property("text").toString())));
        }
        checkDockPanelNoOverflow(QStringLiteral("looks"), QStringLiteral("looksPanel"));
        ctrl->lookBrowser()->setCategory(QStringLiteral("all"));
        checkDockPanelNoOverflow(QStringLiteral("light"), QStringLiteral("lightPanel"));

        // 检查本次改过样式的对话框与浮层在 6 种语言下均不超出右边界。
        auto checkPopupNoRightOverflow = [&](const char* prop, const char* openMethod) {
            QObject* popup = window->property(prop).value<QObject*>();
            if (!popup) popup = window->findChild<QObject*>(QString::fromLatin1(prop));
            QVERIFY2(popup != nullptr, prop);
            QVERIFY(QMetaObject::invokeMethod(popup, openMethod));
            QTRY_VERIFY(popup->property("opened").toBool());
            QTest::qWait(30);
            auto* content = popup->property("contentItem").value<QQuickItem*>();
            QVERIFY(content != nullptr);
            const qreal contentRight = content->mapToScene(QPointF(content->width(), 0)).x();
            std::function<void(QQuickItem*)> checkChildren = [&](QQuickItem* item) {
                if (!item || !item->isVisible()) return;
                if (item->width() > 0.5 && item->height() > 0.5 && !item->inherits("QQuickFlickable")) {
                    const qreal right = item->mapToScene(QPointF(item->width(), 0)).x();
                    QVERIFY2(right <= contentRight + 2.5,
                             qPrintable(QStringLiteral("%1[%2] child %3 overflows right (%4 > %5)")
                                            .arg(QLatin1String(prop), locale,
                                                 item->objectName().isEmpty() ? QString::fromLatin1(item->metaObject()->className()) : item->objectName())
                                            .arg(right, 0, 'f', 1).arg(contentRight, 0, 'f', 1)));
                }
                if (!item->clip()) {
                    for (QQuickItem* child : item->childItems()) checkChildren(child);
                }
            };
            checkChildren(content);
            QVERIFY(QMetaObject::invokeMethod(popup, "close"));
            QTRY_VERIFY(!popup->property("visible").toBool());
        };
        checkPopupNoRightOverflow("copyPasteScopeDialog", "openForCopy");
        checkPopupNoRightOverflow("presetSaveDialog", "openForNewPreset");
        checkPopupNoRightOverflow("displayColorPopup", "open");
        checkPopupNoRightOverflow("aboutPopup", "open");
        checkPopupNoRightOverflow("agentSettingsPopup", "open");
        QVERIFY(QMetaObject::invokeMethod(dock, "openProcessingPopup"));
        QTest::qWait(30);
        if (QObject* proc = window->findChild<QObject*>(QStringLiteral("processingPopup"))) {
            QTRY_VERIFY(proc->property("opened").toBool());
            auto* content = proc->property("contentItem").value<QQuickItem*>();
            QVERIFY(content != nullptr);
            const qreal contentRight = content->mapToScene(QPointF(content->width(), 0)).x();
            for (QQuickItem* child : content->childItems()) {
                if (child && child->isVisible() && child->width() > 0.5) {
                    QVERIFY2(child->mapToScene(QPointF(child->width(), 0)).x() <= contentRight + 2.5,
                             qPrintable(QStringLiteral("processingPopup[%1] overflow").arg(locale)));
                }
            }
            QVERIFY(QMetaObject::invokeMethod(proc, "close"));
        }

        // 检查编辑库损坏恢复横幅（StoreRecoveryBanner）在 6 种语言下均不超出自身与画布右边界。
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->photoIdentity()->recoveryBannerVisible(), 5000);
        QTest::qWait(40);
        auto* banner = findItem(window, QStringLiteral("storeRecoveryBanner"));
        auto* canvasArea = findItem(window, QStringLiteral("editorCanvasArea"));
        QVERIFY(banner != nullptr && canvasArea != nullptr && banner->isVisible());
        const qreal bannerRight = banner->mapToScene(QPointF(banner->width(), 0)).x();
        const qreal canvasRight = canvasArea->mapToScene(QPointF(canvasArea->width(), 0)).x();
        QVERIFY2(bannerRight <= canvasRight + 2.5,
                 qPrintable(QStringLiteral("storeRecoveryBanner[%1] overflows canvas (%2 > %3)")
                                .arg(locale).arg(bannerRight, 0, 'f', 1).arg(canvasRight, 0, 'f', 1)));
        std::function<void(QQuickItem*)> checkItemRight = [&](QQuickItem* item) {
            if (!item || !item->isVisible()) return;
            if (item->width() > 0.5 && item->height() > 0.5) {
                const qreal r = item->mapToScene(QPointF(item->width(), 0)).x();
                QVERIFY2(r <= bannerRight + 2.5,
                         qPrintable(QStringLiteral("storeRecoveryBanner[%1] child %2 overflows right (%3 > %4)")
                                        .arg(locale, item->objectName()).arg(r, 0, 'f', 1).arg(bannerRight, 0, 'f', 1)));
            }
            for (QQuickItem* child : item->childItems()) checkItemRight(child);
        };
        checkItemRight(banner);
        ctrl->photoIdentity()->dismissRecoveryNotice();
        QTRY_VERIFY(!ctrl->photoIdentity()->recoveryBannerVisible());

        // 检查内容变更询问弹窗（PhotoContentChangedDialog）在 6 种语言下均不超出右边界。
        QObject* changedDlg = window->property("contentChangedDialog").value<QObject*>();
        QVERIFY(changedDlg != nullptr);
        ctrl->photoIdentity()->beginOpenDecision(photoPath, ctrl->currentPhotoEpoch(), QStringLiteral("fp-style-test"));
        QTRY_VERIFY(changedDlg->property("opened").toBool());
        QTest::qWait(30);
        auto* dlgContent = changedDlg->property("contentItem").value<QQuickItem*>();
        QVERIFY(dlgContent != nullptr);
        const qreal dlgRight = dlgContent->mapToScene(QPointF(dlgContent->width(), 0)).x();
        std::function<void(QQuickItem*)> checkDlgRight = [&](QQuickItem* item) {
            if (!item || !item->isVisible()) return;
            if (item->width() > 0.5 && item->height() > 0.5) {
                const qreal r = item->mapToScene(QPointF(item->width(), 0)).x();
                QVERIFY2(r <= dlgRight + 2.5,
                         qPrintable(QStringLiteral("photoContentChangedDialog[%1] child %2 overflows right (%3 > %4)")
                                        .arg(locale, item->objectName()).arg(r, 0, 'f', 1).arg(dlgRight, 0, 'f', 1)));
            }
            for (QQuickItem* child : item->childItems()) checkDlgRight(child);
        };
        checkDlgRight(dlgContent);
        ctrl->photoIdentity()->dismissDecisionDialog();
        QTRY_VERIFY(!changedDlg->property("visible").toBool());
        rawlab::SharedEditStore::releaseForDataDir(dataDir);
    }
};

QTEST_MAIN(StyleAlignTests)
#include "style_align_tests.moc"
