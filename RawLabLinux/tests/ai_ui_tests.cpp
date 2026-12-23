#include "ai_test_support.h"

#include "Bridge/AiDenoise/AiDenoiseController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/Workflow/WorkflowController.h"

#include <QFileInfo>
#include <QImage>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <memory>
#include <optional>

using namespace ai_test;
using rawlab::AiDenoiseController;
using Phase = AiDenoiseController::Phase;

namespace {

bool containsHan(const QString& text) {
    static const QRegularExpression pattern(QStringLiteral("[\\x{4E00}-\\x{9FFF}]"));
    return pattern.match(text).hasMatch();
}

qreal luminance(const QColor& color) {
    const auto linear = [](qreal v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

// 文字与底色的对比度，算上自己和上级控件的不透明度；页面底色取卡片的颜色。
qreal buttonTextContrast(const QQuickItem* button) {
    qreal opacity = 1.0;
    for (const QQuickItem* i = button; i; i = i->parentItem()) opacity *= i->opacity();
    const QColor page(QStringLiteral("#212124"));
    const auto shown = [&](const char* part) {
        const QColor c = button->property(part).value<QQuickItem*>()->property("color").value<QColor>();
        const auto mix = [&](qreal over, qreal under) { return over * opacity + under * (1.0 - opacity); };
        return QColor::fromRgbF(static_cast<float>(mix(c.redF(), page.redF())), static_cast<float>(mix(c.greenF(), page.greenF())),
                                static_cast<float>(mix(c.blueF(), page.blueF())));
    };
    const qreal text = luminance(shown("contentItem"));
    const qreal back = luminance(shown("background"));
    return (qMax(text, back) + 0.05) / (qMin(text, back) + 0.05);
}

void collectTextItems(QQuickItem* item, QList<QQuickItem*>& out) {
    if (!item || !item->isVisible()) return;
    if (item->property("text").typeId() == QMetaType::QString && !item->property("text").toString().isEmpty()) out.append(item);
    for (QQuickItem* child : item->childItems()) collectTextItems(child, out);
}

}  // namespace

// 用真实主窗口和核心替身走一遍每种状态。设置 RAWLAB_AI_SCREENSHOT_DIR 时顺带保存截图供人工查看。
class AiUiTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        shots_ = qEnvironmentVariable("RAWLAB_AI_SCREENSHOT_DIR");
        qputenv("XDG_CACHE_HOME", cache_.path().toUtf8());
    }

    void init() {
        data_.emplace();
        QVERIFY(data_->isValid());
        qputenv("RAWLAB_DATA_DIR", data_->path().toUtf8());
    }

    void cleanup() {
        engine_.reset();
        data_.reset();
        qunsetenv("RAWLAB_DATA_DIR");
        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
    }

    void modelStates_data() { locales(); }
    void modelStates() {
        loadWindow();
        if (QTest::currentTestFailed()) return;

        core_->capability = {};
        useServices(package_.descriptor());
        controller_->openFile(fixture("bayer-demosaic.dng"));
        QTRY_VERIFY_WITH_TIMEOUT(controller_->settledEpoch() > 0u && !controller_->busy(), 15000);
        QTRY_COMPARE(ai().phase(), Phase::UnavailableBuild);
        QVERIFY(!visible("aiDownloadButton"));
        QVERIFY(!visible("aiManageModelButton"));
        checkPanel("unavailable");
        checkDialog("unavailable");

        core_->capability = FakeAiCore().capability;
        core_->capability.hardware = false;
        core_->capability.inventory.devices[0].available = false;
        core_->capability.inventory.devices[0].error = QStringLiteral("Software Vulkan driver is visible; hide lavapipe to use this GPU");
        useServices(package_.descriptor());
        QTRY_COMPARE(ai().phase(), Phase::NoHardware);
        QVERIFY(!visible("aiDownloadButton"));
        checkPanel("no-hardware");
        checkDialog("no-hardware", [this](QQuickItem* area) {
            // 同一个原因只写一次；没有显卡可用时，不能显示成已经选好了。
            QCOMPARE(textsContaining(area, QStringLiteral("hide lavapipe")).size(), 1);
            for (const QQuickItem* row : items("aiDeviceRow")) QVERIFY(!row->property("selected").toBool());
        });

        const auto probing = std::make_shared<QSemaphore>();
        core_->onProbe = [probing] { probing->acquire(); };
        useServices(package_.descriptor());
        QCOMPARE(ai().phase(), Phase::Probing);
        checkPanel("probing");
        checkDialog("probing");
        probing->release(100);
        QTRY_COMPARE(ai().phase(), Phase::NoHardware);

        // 用真实目录的描述，保证真实的文件名、网址和大小也放得下。
        core_->capability = FakeAiCore().capability;
        useServices(*rawlab::bundledAiModelDescriptor());
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        QVERIFY(visible("aiDownloadButton"));
        checkPanel("no-model");
        checkDialog("no-model", [this](QQuickItem* area) {
            QCOMPARE(textsContaining(area, QStringLiteral("Linux")).size(), 1);
        });
        const QString wrong = data_->filePath(QStringLiteral("wrong.tar.gz"));
        QVERIFY(writeFile(wrong, "not a model"));
        ai().importModel(QUrl::fromLocalFile(wrong));
        QTRY_COMPARE(ai().phase(), Phase::Failed);
        QCOMPARE(item("aiDownloadButton")->property("text").toString(), controller_->trKey(QStringLiteral("下载模型")));
        checkPanel("wrong-import");
        checkDialog("wrong-import");

        LoopbackServer stalled({200, package_.archive, {}, true, package_.archive.size() / 3});
        useServices(package_.descriptor(stalled.url()));
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        ai().downloadModel();
        QTRY_VERIFY(ai().progress() > 0.0);
        QVERIFY(visible("aiCancelModelButton"));
        checkPanel("downloading");
        checkDialog("downloading", [this](QQuickItem*) {
            // 下载期间不能换显卡，可选的那几行也不能再像能点的样子。
            QVERIFY(!ai().canSelectDevice());
            const QColor usable(QStringLiteral("#eeeef2"));
            for (QQuickItem* row : items("aiDeviceRow")) {
                QVERIFY(!textsContaining(row, {}).isEmpty());
                for (const QQuickItem* text : textsContaining(row, {})) QVERIFY(text->property("color").value<QColor>() != usable);
            }
        });
        ai().cancelModelTask();
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        checkPanel("download-cancelled");
        checkDialog("download-cancelled");

        LoopbackServer missing({404});
        useServices(package_.descriptor(missing.url()));
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        ai().downloadModel();
        QTRY_COMPARE(ai().phase(), Phase::Failed);
        QCOMPARE(item("aiDownloadButton")->property("text").toString(), controller_->trKey(QStringLiteral("重试")));
        checkPanel("download-failed");
        checkDialog("download-failed");

        // 校验和安装只占一瞬间，在状态变化时直接检查；先看面板，删掉模型后再看对话框。
        LoopbackServer working({200, package_.archive});
        const QStringList stages{QStringLiteral("verifying"), QStringLiteral("installing")};
        const auto installWhileChecking = [&](const QString& prefix, const std::function<QQuickItem*()>& area) {
            QStringList seen;
            const auto connection = connect(&ai(), &AiDenoiseController::changed, this, [&] {
                const QString stage = ai().phase() == Phase::Verifying ? stages[0] : ai().phase() == Phase::Installing ? stages[1] : QString();
                if (stage.isEmpty() || seen.contains(stage)) return;
                seen.append(stage);
                checkNow(prefix + stage, area());
            });
            useServices(package_.descriptor(working.url()));
            QTRY_COMPARE(ai().phase(), Phase::NoModel);
            ai().downloadModel();
            QTRY_COMPARE(ai().phase(), Phase::Ready);
            disconnect(connection);
            QCOMPARE(seen, stages);
        };
        installWhileChecking(QStringLiteral("panel-"), [this] { showPanel(); return item("aiDenoiseCard"); });

        QObject* dialog = window_->property("aiModelDialog").value<QObject*>();
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTRY_VERIFY(visible("aiDialogRemoveButton"));
        QVERIFY(QMetaObject::invokeMethod(item("aiDialogRemoveButton"), "clicked"));
        QVERIFY(visible("aiRemoveConfirm"));
        auto* dialogArea = dialog->property("contentItem").value<QQuickItem*>();
        check(QStringLiteral("dialog-remove-confirm"), dialogArea);
        QVERIFY(QMetaObject::invokeMethod(item("aiRemoveConfirmButton"), "clicked"));
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        installWhileChecking(QStringLiteral("dialog-"), [dialogArea] { return dialogArea; });
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QVERIFY2(warnings_.isEmpty(), warnings_.isEmpty() ? "" : qPrintable(warnings_.first().toString()));
    }

    void photoStates_data() { locales(); }
    void photoStates() {
        loadWindow();
        if (QTest::currentTestFailed()) return;
        QVERIFY(installPackage(package_, data_->filePath(QStringLiteral("AI/DualDn/")) + sha256(package_.member("manifest.json"))));
        useServices(package_.descriptor());
        controller_->openFile(fixture("bayer-demosaic.dng"));
        QTRY_VERIFY_WITH_TIMEOUT(controller_->settledEpoch() > 0u && !controller_->busy(), 15000);
        QTRY_COMPARE(ai().phase(), Phase::Ready);
        QTRY_VERIFY(ai().canStart());
        checkPanel("ready");
        checkDialog("ready", [this](QQuickItem*) {
            const QList<QQuickItem*> rows = items("aiDeviceRow");
            QCOMPARE(rows.size(), 2);
            QVERIFY(rows[0]->property("selected").toBool());
        });
        ai().setQualityMode(true);
        checkPanel("quality-mode");
        ai().setQualityMode(false);

        HeldPrepare held;
        held.install(*core_);
        ai().setEnabled(true);
        QTRY_VERIFY(ai().progress() > 0.0);
        QVERIFY(visible("aiCancelPrepareButton"));
        QVERIFY(!visible("aiCanvasStatus"));
        checkPanel("preparing");
        // 处理期间不能换模式，但要看得清选中的是哪个。
        for (const char* name : {"aiModeFastButton", "aiModeQualityButton"}) {
            QVERIFY(!item(name)->isEnabled());
            const qreal contrast = buttonTextContrast(item(name));
            QVERIFY2(contrast >= 4.5, qPrintable(QStringLiteral("%1 %2").arg(QLatin1String(name)).arg(contrast)));
        }
        ai().cancelPrepare();
        checkPanel("cancelled");
        ai().retry();
        QTRY_VERIFY(ai().progress() > 0.0);

        // 核心替身放行后，真实渲染会因为没有显卡而失败，所以“已应用”只存在一瞬间，在状态变化时直接检查。
        bool appliedChecked = false;
        const auto connection = connect(&ai(), &AiDenoiseController::changed, this, [&] {
            if (!ai().applied() || appliedChecked) return;
            appliedChecked = true;
            QVERIFY(visible("aiStrengthSliderRow"));
            QVERIFY(visible("csAiNotice"));
            QVERIFY(!visible("aiCanvasStatus"));
            showPanel();
            save("panel-applied");
        });
        held.proceed.release();
        QTRY_COMPARE_WITH_TIMEOUT(ai().phase(), Phase::Failed, 15000);
        disconnect(connection);
        QVERIFY(appliedChecked);

        core_->onPrepare = [](const rawlab::AiPrepareRequest&, const rawlab::AiPrepareProgress&) {
            return rawlab::AiPrepareResult{rawlab::AiPrepareResult::Status::Failed,
                                           QStringLiteral("GPU device lost while running the noise model")};
        };
        ai().retry();
        QTRY_COMPARE(ai().phase(), Phase::Failed);
        QVERIFY(visible("aiCanvasStatus"));
        QVERIFY(visible("aiRetryButton"));
        checkPanel("failed");
        check("canvas-failed", item("aiCanvasStatus"));

        QObject* exportDialog = window_->property("exportDialog").value<QObject*>();
        QVERIFY(QMetaObject::invokeMethod(exportDialog, "open"));
        QTRY_VERIFY(exportDialog->property("opened").toBool());
        QVERIFY(visible("exportAiBlockedText"));
        QVERIFY(!item("exportConfirmButton")->isEnabled());
        check("export-blocked", item("exportAiBlocked"));
        // 对话框挡住了面板和画面上的按钮，所以要能在这里直接重试或关闭。
        const size_t before = core_->requests().size();
        QVERIFY(visible("exportAiRetryButton"));
        QVERIFY(QMetaObject::invokeMethod(item("exportAiRetryButton"), "clicked"));
        QTRY_COMPARE(core_->requests().size(), before + 1u);
        QTRY_COMPARE(ai().phase(), Phase::Failed);
        QVERIFY(QMetaObject::invokeMethod(item("exportAiTurnOffButton"), "clicked"));
        QVERIFY(item("exportConfirmButton")->isEnabled());
        QVERIFY(!visible("exportAiBlocked"));
        QVERIFY(QMetaObject::invokeMethod(exportDialog, "close"));

        QTRY_VERIFY(!visible("aiCanvasStatus"));
        QVERIFY(controller_->flushPendingSave());
        QVERIFY2(warnings_.isEmpty(), warnings_.isEmpty() ? "" : qPrintable(warnings_.first().toString()));
    }

    void savedPhotoStates_data() { locales(); }
    void savedPhotoStates() {
        loadWindow();
        if (QTest::currentTestFailed()) return;
        QVERIFY(installPackage(package_, data_->filePath(QStringLiteral("AI/DualDn/")) + sha256(package_.member("manifest.json"))));
        const QString photo = data_->filePath(QStringLiteral("photos/a.dng"));
        const QString x3f = data_->filePath(QStringLiteral("photos/b.x3f"));
        QVERIFY(QDir().mkpath(QFileInfo(photo).path()));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), photo));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), x3f));
        saveEditWithAi(photo);
        useServices(package_.descriptor());
        HeldPrepare held;
        held.install(*core_);
        controller_->openFile(photo);
        QTRY_VERIFY(ai().progress() > 0.0);
        QVERIFY(visible("aiCanvasStatus"));
        check("canvas-preparing", item("aiCanvasStatus"));

        // AI 接管期间普通降噪不能改，但要看得清保留的是哪一档。
        int choices = 0;
        for (const QQuickItem* label : textsContaining(item("denoiseCard"), {})) {
            const QQuickItem* button = label->parentItem();
            if (!button->inherits("QQuickAbstractButton")) continue;
            ++choices;
            QVERIFY(!button->isEnabled());
            const qreal contrast = buttonTextContrast(button);
            QVERIFY2(contrast >= 3.0, qPrintable(QStringLiteral("%1 %2").arg(label->property("text").toString()).arg(contrast)));
        }
        QVERIFY(choices >= 3);

        // 重置普通降噪也会关掉 AI，与 Mac 相同，提示里要写明。
        QCOMPARE(item("resetDenoiseButton")->property("tooltipText").toString(),
                 controller_->trKey(QStringLiteral("重置全部降噪设置，并关闭 AI 降噪")));
        showPanel();
        QTest::mouseMove(window_, item("resetDenoiseButton")->mapToScene(QPointF(11, 11)).toPoint());
        QTest::qWait(shots_.isEmpty() ? 0 : 700);
        save(QStringLiteral("denoise-reset-tooltip"));
        QTest::mouseMove(window_, QPoint(2, 2));

        ai().cancelPrepare();
        QTRY_VERIFY(visible("aiCanvasRetryButton"));
        check("canvas-cancelled", item("aiCanvasStatus"));
        checkPanel("saved-cancelled");
        showWholeWindow("window-min", QSize(1000, 680));

        ai().selectDevice(QStringLiteral("gpu-0"));
        ai().cancelPrepare();
        core_->capability.inventory.devices[0].id = QStringLiteral("gpu-replaced");
        QTRY_VERIFY(ai().canSelectDevice());
        ai().refreshDevices();
        QTRY_COMPARE(ai().phase(), Phase::Failed);
        checkPanel("device-missing");
        checkDialog("device-missing");
        ai().selectDevice({});
        ai().setEnabled(false);

        controller_->openFile(x3f);
        controller_->setX3fMode(static_cast<int>(SONY2FUJI_X3F_NORMAL));
        QTRY_VERIFY(!ai().canStart());
        checkPanel("x3f-unsupported");

        auto* menuItem = item("aiModelMenuItem");
        QVERIFY(menuItem);
        QObject* menu = menuItem->property("menu").value<QObject*>();
        QVERIFY(menu);
        QVERIFY(QMetaObject::invokeMethod(menu, "open"));
        QTRY_VERIFY(menu->property("opened").toBool());
        check("menu", menuItem);
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));
        QVERIFY2(warnings_.isEmpty(), warnings_.isEmpty() ? "" : qPrintable(warnings_.first().toString()));
    }

    void batchExportShowsTheReason_data() { locales(); }
    void batchExportShowsTheReason() {
        loadWindow();
        if (QTest::currentTestFailed()) return;
        const QString photo = data_->filePath(QStringLiteral("photos/a.dng"));
        QVERIFY(QDir().mkpath(QFileInfo(photo).path()));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), photo));
        saveEditWithAi(photo);
        useServices(package_.descriptor());
        controller_->openDirectory(QFileInfo(photo).path());
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        QVERIFY(visible("aiCanvasStatus"));
        check("canvas-no-model", item("aiCanvasStatus"));
        QCOMPARE(item("aiCanvasManageButton")->property("text").toString(), controller_->trKey(QStringLiteral("下载模型")));

        rawlab::WorkflowController& workflow = *controller_->workflow();
        workflow.selectAllVisible();
        QObject* dialog = window_->property("batchExportDialog").value<QObject*>();
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(workflow.startBatchExport(data_->filePath(QStringLiteral("out")), {}, 0, 0, 0, 90, 0, 0, 0, false, false));
        QTRY_VERIFY_WITH_TIMEOUT(!workflow.batchExportRunning(), 15000);
        QCOMPARE(workflow.batchExportFailed(), 1);
        QTRY_VERIFY(visible("batchItemMessage"));
        check("batch-failed", item("batchItemMessage"));
        // 下一步可以直接在这里打开模型管理，关掉后回到批量导出。
        QVERIFY(visible("batchAiManageButton"));
        QVERIFY(QMetaObject::invokeMethod(item("batchAiManageButton"), "clicked"));
        QObject* models = window_->property("aiModelDialog").value<QObject*>();
        QTRY_VERIFY(models->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(models, "close"));
        QTRY_VERIFY(!models->property("visible").toBool());
        QVERIFY(dialog->property("opened").toBool());
        QTRY_VERIFY(dialog->property("activeFocus").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QVERIFY2(warnings_.isEmpty(), warnings_.isEmpty() ? "" : qPrintable(warnings_.first().toString()));
    }

private:
    static void locales() {
        QTest::addColumn<QString>("locale");
        for (const char* name : {"zh_CN", "en_US", "de_DE", "fr_FR", "ja_JP", "es_ES"}) {
            QTest::newRow(name) << QString::fromLatin1(name);
        }
    }

    void loadWindow() {
        QFETCH(QString, locale);
        locale_ = locale.left(2);
        QLocale::setDefault(QLocale(locale));
        core_ = std::make_shared<FakeAiCore>();
        warnings_.clear();
        engine_.emplace();
        connect(&*engine_, &QQmlApplicationEngine::warnings, this, [this](const QList<QQmlError>& list) { warnings_ += list; });
        engine_->loadFromModule("RawLabLinux", "Main");
        QVERIFY(!engine_->rootObjects().isEmpty());
        window_ = qobject_cast<QQuickWindow*>(engine_->rootObjects().constFirst());
        QVERIFY(window_);
        controller_ = window_->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(controller_);
        controller_->setGpuMode(SONY2FUJI_GPU_OFF);
        controller_->setPreviewLongEdge(256);
        QObject* dock = window_->property("inspectorDock").value<QObject*>();
        QVERIFY(dock);
        dock->setProperty("activeGroup", QStringLiteral("detail"));
    }

    void saveEditWithAi(const QString& photo) {
        rawlab::EditStoreBridge store;
        store.setDataDir(data_->path());
        rawlab::DarkroomState state;
        state.params.aiDenoiseEnabled = true;
        QVERIFY(store.savePhotoEdit(photo, state, false));
    }

    void useServices(const rawlab::AiModelDescriptor& descriptor) {
        rawlab::AiDenoiseServices services;
        services.core = core_;
        services.descriptor = descriptor;
        services.download.allowLoopbackHttp = true;
        services.debounceMs = 0;
        ai().setServices(services);
    }

    AiDenoiseController& ai() { return *controller_->ai(); }
    // 列表里的行不在 QObject 树上，要沿画面树找。
    static QQuickItem* findVisual(QQuickItem* root, const QString& name) {
        if (root->objectName() == name) return root;
        for (QQuickItem* child : root->childItems()) {
            if (QQuickItem* found = findVisual(child, name)) return found;
        }
        return nullptr;
    }
    QQuickItem* item(const char* name) {
        const QString key = QString::fromLatin1(name);
        auto* found = window_->findChild<QQuickItem*>(key);
        return found ? found : findVisual(window_->contentItem(), key);
    }
    static void collectNamed(QQuickItem* root, const QString& name, QList<QQuickItem*>& out) {
        if (!root->isVisible()) return;
        if (root->objectName() == name) out.append(root);
        for (QQuickItem* child : root->childItems()) collectNamed(child, name, out);
    }
    QList<QQuickItem*> items(const char* name) {
        QList<QQuickItem*> out;
        collectNamed(window_->contentItem(), QString::fromLatin1(name), out);
        return out;
    }
    static QList<QQuickItem*> textsContaining(QQuickItem* area, const QString& part) {
        QList<QQuickItem*> all;
        collectTextItems(area, all);
        QList<QQuickItem*> out;
        for (QQuickItem* i : all) if (i->property("text").toString().contains(part)) out.append(i);
        return out;
    }
    bool visible(const char* name) {
        const QQuickItem* found = item(name);
        return found && found->isVisible();
    }

    void save(const QString& name) {
        if (shots_.isEmpty()) return;
        QVERIFY(window_->grabWindow().save(QStringLiteral("%1/%2-%3.png").arg(shots_, name, locale_)));
    }

    // 把 AI 卡片滚动到可见区域中间。
    void showPanel() {
        auto* flickable = item("inspectorAdjustmentsScroll")->property("contentItem").value<QQuickItem*>();
        QVERIFY(flickable);
        const auto* card = item("aiDenoiseCard");
        const qreal top = card->mapToItem(flickable, QPointF(0, 0)).y() + flickable->property("contentY").toReal();
        const qreal limit = flickable->property("contentHeight").toReal() - flickable->height();
        flickable->setProperty("contentY", qBound(0.0, top - 60.0, qMax(0.0, limit)));
    }

    void checkPanel(const char* state) {
        QTest::qWait(30);
        showPanel();
        check(QStringLiteral("panel-") + QString::fromLatin1(state), item("aiDenoiseCard"));
    }

    // 最小窗口里 AI 卡片也要完整可用。
    void showWholeWindow(const char* name, const QSize& size) {
        const QSize previous = window_->size();
        window_->resize(size);
        QTRY_COMPARE(window_->size(), size);
        QTest::qWait(100);
        showPanel();
        check(QString::fromLatin1(name), item("aiDenoiseCard"));
        const QRectF card = item("aiDenoiseCard")->mapRectToScene(QRectF(QPointF(), item("aiDenoiseCard")->size()));
        QVERIFY(card.left() >= 0.0 && card.right() <= size.width());
        QVERIFY(card.top() >= 0.0 && card.top() < size.height());
        window_->resize(previous);
        QTRY_COMPARE(window_->size(), previous);
    }

    void checkDialog(const char* state, const std::function<void(QQuickItem*)>& extra = {}) {
        QObject* dialog = window_->property("aiModelDialog").value<QObject*>();
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        auto* area = dialog->property("contentItem").value<QQuickItem*>();
        check(QStringLiteral("dialog-") + QString::fromLatin1(state), area);
        if (extra) extra(area);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }

    // 区域里的文字都要翻译过、没有残留的占位符，并且不超出自己和所在区域的宽度。
    void check(const QString& name, QQuickItem* area) {
        QTest::qWait(shots_.isEmpty() ? 60 : 300);
        checkNow(name, area);
    }

    // 不处理事件，供一闪而过的状态使用；抓图会先完成布局。
    void checkNow(const QString& name, QQuickItem* area) {
        QVERIFY2(area, qPrintable(name));
        (void)window_->grabWindow();
        save(name);
        QList<QQuickItem*> items;
        collectTextItems(area, items);
        QVERIFY2(!items.isEmpty(), qPrintable(name));
        for (QQuickItem* textItem : items) {
            const QString text = textItem->property("text").toString();
            const QByteArray where = (name + QStringLiteral(": ") + text).toUtf8();
            QVERIFY2(locale_ == QLatin1String("zh") || locale_ == QLatin1String("ja") || !containsHan(text), where.constData());
            QVERIFY2(!text.contains(QStringLiteral("{0}")) && !text.contains(QStringLiteral("{1}")), where.constData());
            const QVariant contentWidth = textItem->property("contentWidth");
            if (contentWidth.isValid()) QVERIFY2(contentWidth.toReal() <= textItem->width() + 1.0, where.constData());
            // 网址只是可点的链接，可以省略；其他文字被截断就会看不懂。
            QVERIFY2(!textItem->property("truncated").toBool() || text.startsWith(QStringLiteral("https://")), where.constData());
            const qreal left = textItem->mapToItem(area, QPointF(0, 0)).x();
            QVERIFY2(left >= -1.0 && left + textItem->width() <= area->width() + 1.0, where.constData());
        }
    }

    QString shots_;
    QString locale_;
    QTemporaryDir cache_;
    std::optional<QTemporaryDir> data_;
    std::optional<QQmlApplicationEngine> engine_;
    ModelPackage package_;
    std::shared_ptr<FakeAiCore> core_;
    QList<QQmlError> warnings_;
    QQuickWindow* window_ = nullptr;
    rawlab::DevelopController* controller_ = nullptr;
};

QTEST_MAIN(AiUiTests)
#include "ai_ui_tests.moc"
