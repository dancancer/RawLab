#include "Bridge/AutoAdjust/AutoAdjustController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/Store/SharedEditStore.h"

#include <QAccessible>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>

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

QString createDarkGreenJpeg(const QDir& dir, const QString& name) {
    QImage img(240, 180, QImage::Format_RGB888);
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            const double fx = static_cast<double>(x) / static_cast<double>(img.width() - 1);
            const double base = 0.03 + 0.22 * fx;
            const int r = std::clamp(static_cast<int>(std::lround(base * 0.90 * 255.0)), 0, 255);
            const int g = std::clamp(static_cast<int>(std::lround(base * 1.12 * 255.0)), 0, 255);
            const int b = std::clamp(static_cast<int>(std::lround(base * 0.90 * 255.0)), 0, 255);
            img.setPixelColor(x, y, QColor(r, g, b));
        }
    }
    const QString path = dir.filePath(name);
    return img.save(path, "JPEG", 95) ? path : QString();
}

void saveInspectorHeaderCrop(QQuickWindow* window, QQuickItem* dock, const QString& outPath, int extraLeft, int extraTop, int extraHeight) {
    const QImage full = window->grabWindow();
    if (full.isNull()) return;
    const qreal dpr = window->devicePixelRatio();
    const QPointF topLeft = dock->mapToScene(QPointF(0, 0));
    const int x = std::max(0, static_cast<int>(std::floor((topLeft.x() - extraLeft) * dpr)));
    const int y = std::max(0, static_cast<int>(std::floor((topLeft.y() - extraTop) * dpr)));
    const int w = std::min(full.width() - x, static_cast<int>(std::ceil((dock->width() + extraLeft) * dpr)));
    const int h = std::min(full.height() - y, static_cast<int>(std::ceil((extraHeight + extraTop) * dpr)));
    if (w > 0 && h > 0) {
        (void)full.copy(x, y, w, h).save(outPath);
    }
}

}  // namespace

class AutoAdjustUiTests final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    void testButtonLayoutSpinnerDisabledHoverMenuShortcutAndScreenshots() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString photoPath = createDarkGreenJpeg(QDir(tempDir.path()), QStringLiteral("wand-ui.jpg"));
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

        auto* ctrl = window->property("controller").value<DevelopController*>();
        auto* dock = window->property("inspectorDock").value<QQuickItem*>();
        QVERIFY(ctrl != nullptr && dock != nullptr);
        ctrl->setDataDir(dataDir);
        ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl->setPreviewLongEdge(320);
        ctrl->setAutoSaveTimerEnabled(false);
        ctrl->openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u && !ctrl->busy(), 15000);
        QTest::qWait(80);

        auto* wandSlot = findItem(dock, QStringLiteral("autoAdjustButtonSlot"));
        auto* wandBtn = findItem(dock, QStringLiteral("autoAdjustButton"));
        auto* resetBtn = findItem(dock, QStringLiteral("resetAdjustmentsButton"));
        QVERIFY(wandSlot != nullptr && wandBtn != nullptr && resetBtn != nullptr);

        // 1. 位置与尺寸：在重置按钮左边，尺寸一致（28×28），使用魔法棒图标。
        const QPointF wandPos = wandBtn->mapToItem(dock, QPointF(0, 0));
        const QPointF resetPos = resetBtn->mapToItem(dock, QPointF(0, 0));
        QCOMPARE(wandBtn->width(), resetBtn->width());
        QCOMPARE(wandBtn->height(), resetBtn->height());
        QVERIFY(wandPos.x() + wandBtn->width() <= resetPos.x() + 0.5);
        QVERIFY(std::abs(wandPos.y() - resetPos.y()) < 1.0);
        QCOMPARE(wandBtn->property("iconKind").toString(), QStringLiteral("Auto"));
        QVERIFY(wandBtn->isEnabled());

        // 若测试环境要求导出截图，保存“能用时”的调整栏顶部截图。
        const QString shotsDir = qEnvironmentVariable("RAWLAB_SAVE_WAND_SHOTS_DIR");
        if (!shotsDir.isEmpty()) {
            QDir().mkpath(shotsDir);
            saveInspectorHeaderCrop(window, dock, QDir(shotsDir).filePath(QStringLiteral("inspector-header-enabled.png")), 0, 0, 120);
        }

        // 2. 编辑菜单项与快捷键 Ctrl+U
        QObject* menuItem = window->findChild<QObject*>(QStringLiteral("autoAdjustMenuItem"));
        QVERIFY(menuItem != nullptr);
        QCOMPARE(menuItem->property("text").toString(), ctrl->trKey(QStringLiteral("自动调整")));
        QCOMPARE(menuItem->property("shortcutHint").toString(), QStringLiteral("Ctrl+U"));
        QVERIFY(menuItem->property("enabled").toBool());

        // 快捷键 Ctrl+U 触发自动调整
        window->requestActivate();
        QTest::qWait(40);
        QTest::keyClick(window, Qt::Key_U, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl->autoAdjust()->running() && !ctrl->busy() && ctrl->exposureEv() > 0.0, 15000);
        QCOMPARE(ctrl->undoCount(), 1);
        ctrl->undo();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl->busy() && std::abs(ctrl->exposureEv()) < 1e-4, 10000);

        // 快捷键参考对话框列出了“自动调整”和“Ctrl+U”
        QObject* shortcutsDlg = window->property("shortcutsDialog").value<QObject*>();
        QVERIFY(shortcutsDlg != nullptr);
        QVERIFY(QMetaObject::invokeMethod(shortcutsDlg, "open"));
        QTRY_VERIFY(shortcutsDlg->property("opened").toBool());
        QTest::qWait(30);
        auto* dlgContent = shortcutsDlg->property("contentItem").value<QQuickItem*>();
        QVERIFY(dlgContent != nullptr);
        bool foundWandShortcut = false;
        std::function<void(QQuickItem*)> walkTexts = [&](QQuickItem* item) {
            if (!item || foundWandShortcut) return;
            if (item->property("text").toString() == QStringLiteral("Ctrl+U")) {
                foundWandShortcut = true;
                return;
            }
            for (QQuickItem* c : item->childItems()) walkTexts(c);
        };
        walkTexts(dlgContent);
        QVERIFY(foundWandShortcut);
        QVERIFY(QMetaObject::invokeMethod(shortcutsDlg, "close"));
        QTRY_VERIFY(!shortcutsDlg->property("visible").toBool());

        // 3. 计算中状态：图标原地换成小转圈、按钮尺寸与位置不跳动、不能再按、读屏状态可读。
        {
            std::mutex m;
            std::condition_variable cv;
            bool entered = false;
            bool release = false;
            ctrl->autoAdjust()->setTestOperation([&](const AutoAdjustJob&, const std::shared_ptr<std::atomic<bool>>& flag) {
                {
                    std::lock_guard<std::mutex> lk(m);
                    entered = true;
                }
                cv.notify_all();
                {
                    std::unique_lock<std::mutex> lk(m);
                    cv.wait_for(lk, std::chrono::seconds(5), [&] { return release || flag->load(std::memory_order_acquire); });
                }
                AutoAdjustResult res{};
                res.cancelled = true;
                res.status = SONY2FUJI_STATUS_CANCELLED;
                return res;
            });

            const QRectF geomBefore(wandBtn->mapToItem(dock, QPointF(0, 0)), QSizeF(wandBtn->width(), wandBtn->height()));
            QMetaObject::invokeMethod(wandBtn, "click");
            {
                std::unique_lock<std::mutex> lk(m);
                QVERIFY(cv.wait_for(lk, std::chrono::seconds(5), [&] { return entered; }));
            }
            QVERIFY(ctrl->autoAdjust()->running());
            QVERIFY(!wandBtn->isEnabled());
            auto* spinner = findItem(wandBtn, QStringLiteral("autoAdjustButtonSpinner"));
            QVERIFY(spinner != nullptr);
            QVERIFY(spinner->isVisible());
            QVERIFY(spinner->property("running").toBool());
            const QRectF geomDuring(wandBtn->mapToItem(dock, QPointF(0, 0)), QSizeF(wandBtn->width(), wandBtn->height()));
            QCOMPARE(geomDuring, geomBefore);
            QCOMPARE(QQmlProperty(wandBtn, QStringLiteral("Accessible.name"), qmlContext(wandBtn)).read().toString(),
                     QStringLiteral("自动调整"));
            QCOMPARE(QQmlProperty(wandBtn, QStringLiteral("Accessible.description"), qmlContext(wandBtn)).read().toString(),
                     QStringLiteral("正在自动调整…"));
            if (QAccessibleInterface* ax = QAccessible::queryAccessibleInterface(wandBtn)) {
                QCOMPARE(ax->text(QAccessible::Name), QStringLiteral("自动调整"));
                QCOMPARE(ax->text(QAccessible::Description), QStringLiteral("正在自动调整…"));
            }

            // 切出编辑模式时自动作废。
            QVERIFY(QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("selection"))));
            QVERIFY(!ctrl->autoAdjust()->running());
            {
                std::lock_guard<std::mutex> lk(m);
                release = true;
            }
            cv.notify_all();
            QVERIFY(QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("editing"))));
            ctrl->autoAdjust()->setTestOperation({});
            QTest::qWait(50);
        }

        // 4. 变灰时悬停仍能弹出禁用原因提示（外层槽位接收悬停）。
        ctrl->setProcessingVersion(2);
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl->busy(), 10000);
        QVERIFY(!wandBtn->isEnabled());
        QCOMPARE(ctrl->autoAdjust()->disabledReason(), QStringLiteral("自动调整仅支持处理版本 v3 及以上。"));

        const QPoint wandCenter = wandSlot->mapToScene(QPointF(wandSlot->width() * 0.5, wandSlot->height() * 0.5)).toPoint();
        QTest::mouseMove(window, QPoint(10, 10));
        QTest::qWait(40);
        QTest::mouseMove(window, wandCenter);
        QTRY_VERIFY_WITH_TIMEOUT(QQmlProperty(wandSlot, QStringLiteral("ToolTip.visible"), qmlContext(wandSlot)).read().toBool(), 2500);
        QCOMPARE(QQmlProperty(wandSlot, QStringLiteral("ToolTip.text"), qmlContext(wandSlot)).read().toString(),
                 QStringLiteral("自动调整仅支持处理版本 v3 及以上。"));

        if (!shotsDir.isEmpty()) {
            QTest::qWait(80);
            saveInspectorHeaderCrop(window, dock, QDir(shotsDir).filePath(QStringLiteral("inspector-header-disabled-hover.png")), 140, 56, 120);
        }

        QTest::mouseMove(window, QPoint(10, 10));
        ctrl->setProcessingVersion(5);
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl->busy(), 10000);
        QVERIFY(wandBtn->isEnabled());

        SharedEditStore::releaseForDataDir(dataDir);
    }

    void testNarrowHeaderLayoutAcrossLocales_data() {
        QTest::addColumn<QString>("locale");
        QTest::newRow("zh-Hans") << QStringLiteral("zh_CN");
        QTest::newRow("en") << QStringLiteral("en_US");
        QTest::newRow("de") << QStringLiteral("de_DE");
        QTest::newRow("fr") << QStringLiteral("fr_FR");
        QTest::newRow("ja") << QStringLiteral("ja_JP");
        QTest::newRow("es") << QStringLiteral("es_ES");
    }

    void testNarrowHeaderLayoutAcrossLocales() {
        QFETCH(QString, locale);
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString photoPath = createDarkGreenJpeg(QDir(tempDir.path()), QStringLiteral("narrow.jpg"));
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

        auto* ctrl = window->property("controller").value<DevelopController*>();
        auto* dock = window->property("inspectorDock").value<QQuickItem*>();
        QVERIFY(ctrl != nullptr && dock != nullptr);
        ctrl->setDataDir(dataDir);
        ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl->setPreviewLongEdge(320);
        ctrl->openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u && !ctrl->busy(), 15000);
        QTest::qWait(50);

        auto* wandSlot = findItem(dock, QStringLiteral("autoAdjustButtonSlot"));
        auto* resetBtn = findItem(dock, QStringLiteral("resetAdjustmentsButton"));
        QVERIFY(wandSlot != nullptr && resetBtn != nullptr);
        const QPointF wPos = wandSlot->mapToItem(dock, QPointF(0, 0));
        const QPointF rPos = resetBtn->mapToItem(dock, QPointF(0, 0));
        QVERIFY2(wPos.x() >= 0.0 && wPos.x() + wandSlot->width() <= rPos.x() + 0.5,
                 qPrintable(QStringLiteral("Wand overlaps reset in %1").arg(locale)));
        QVERIFY2(rPos.x() + resetBtn->width() <= dock->width() + 1.0,
                 qPrintable(QStringLiteral("Header overflows right in %1").arg(locale)));

        SharedEditStore::releaseForDataDir(dataDir);
    }
};

QTEST_MAIN(AutoAdjustUiTests)
#include "auto_adjust_ui_tests.moc"
