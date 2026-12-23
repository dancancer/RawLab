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
#include <QTemporaryDir>
#include <QTest>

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
        checkDialog("no-hardware");

        // 用真实目录的描述，保证真实的文件名、网址和大小也放得下。
        core_->capability = FakeAiCore().capability;
        useServices(*rawlab::bundledAiModelDescriptor());
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        QVERIFY(visible("aiDownloadButton"));
        checkPanel("no-model");
        checkDialog("no-model");

        LoopbackServer stalled({200, package_.archive, {}, true, package_.archive.size() / 3});
        useServices(package_.descriptor(stalled.url()));
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        ai().downloadModel();
        QTRY_VERIFY(ai().progress() > 0.0);
        QVERIFY(visible("aiCancelModelButton"));
        checkPanel("downloading");
        checkDialog("downloading");
        ai().cancelModelTask();
        QTRY_COMPARE(ai().phase(), Phase::NoModel);

        LoopbackServer missing({404});
        useServices(package_.descriptor(missing.url()));
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        ai().downloadModel();
        QTRY_COMPARE(ai().phase(), Phase::Failed);
        checkPanel("download-failed");
        checkDialog("download-failed");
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
        checkDialog("ready");

        HeldPrepare held;
        held.install(*core_);
        ai().setEnabled(true);
        QTRY_VERIFY(ai().progress() > 0.0);
        QVERIFY(visible("aiCancelPrepareButton"));
        QVERIFY(!visible("aiCanvasStatus"));
        checkPanel("preparing");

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
        check("export-blocked", item("exportAiBlockedText"));
        QVERIFY(QMetaObject::invokeMethod(exportDialog, "close"));

        ai().setEnabled(false);
        QTRY_VERIFY(!visible("aiCanvasStatus"));
        QVERIFY(controller_->flushPendingSave());
        QVERIFY2(warnings_.isEmpty(), warnings_.isEmpty() ? "" : qPrintable(warnings_.first().toString()));
    }

    void batchExportShowsTheReason_data() { locales(); }
    void batchExportShowsTheReason() {
        loadWindow();
        if (QTest::currentTestFailed()) return;
        const QString photo = data_->filePath(QStringLiteral("photos/a.dng"));
        QVERIFY(QDir().mkpath(QFileInfo(photo).path()));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), photo));
        rawlab::EditStoreBridge store;
        store.setDataDir(data_->path());
        rawlab::DarkroomState state;
        state.params.aiDenoiseEnabled = true;
        QVERIFY(store.savePhotoEdit(photo, state, false));
        useServices(package_.descriptor());
        controller_->openDirectory(QFileInfo(photo).path());
        QTRY_COMPARE(ai().phase(), Phase::NoModel);
        QVERIFY(visible("aiCanvasStatus"));
        check("canvas-no-model", item("aiCanvasStatus"));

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

    void checkDialog(const char* state) {
        QObject* dialog = window_->property("aiModelDialog").value<QObject*>();
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        check(QStringLiteral("dialog-") + QString::fromLatin1(state), dialog->property("contentItem").value<QQuickItem*>());
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }

    // 区域里的文字都要翻译过、没有残留的占位符，并且不超出自己和所在区域的宽度。
    void check(const QString& name, QQuickItem* area) {
        QVERIFY2(area, qPrintable(name));
        QTest::qWait(shots_.isEmpty() ? 60 : 300);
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
            // 按钮上的字必须完整，否则分不清要点哪个。
            const bool onButton = textItem->parentItem() && textItem->parentItem()->inherits("QQuickAbstractButton");
            QVERIFY2(!onButton || !textItem->property("truncated").toBool(), where.constData());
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
