#include "../Agent/AgentController.h"
#include "../Bridge/DevelopController.h"
#include "../Bridge/EditStoreBridge.h"
#include "../Bridge/LocalTools/LocalToolsController.h"
#include "../Bridge/Loupe/LoupeController.h"
#include "../Bridge/Workflow/WorkflowController.h"
#include "../Generated/Strings.g.h"
#include "../Viewport/RawViewportItem.h"
#include "agent/agent_rpc_client.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QHash>
#include <QImage>
#include <QKeySequence>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <functional>
#include <memory>
#include <string_view>
#include <sys/stat.h>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

QString fixturePath(const QString& name) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(name));
}

bool containsCjk(const QString& text) {
    for (const QChar ch : text) {
        const ushort code = ch.unicode();
        if (code >= 0x4E00 && code <= 0x9FFF) {
            return true;
        }
    }
    return false;
}

// 先摆好状态（reset 之后再执行），按键之后 observe 要变成 expected；摆好时还不是，说明确实是按键起的作用。
struct KeyEffect {
    std::function<QVariant()> observe;
    QVariant expected;
    std::function<void()> prepare = {};
};

// 打开三张照片的真实主窗口。
struct KeyWindow {
    explicit KeyWindow(const QString& locale = QStringLiteral("zh_CN")) {
        QLocale::setDefault(QLocale(locale));
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine, [this](const QList<QQmlError>& list) { warnings += list; });
        engine.loadFromModule("RawLabLinux", "Main");
        window = engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        if (!window) return;
        photo = window->property("controller").value<rawlab::DevelopController*>();
        photo->setGpuMode(SONY2FUJI_GPU_OFF);
        photo->setPreviewLongEdge(256);
        photo->setAutoSaveTimerEnabled(false);
        for (const char* name : {"a.png", "b.png", "c.png"}) {
            QImage image(160, 120, QImage::Format_RGB32);
            image.fill(QColor(120, 90, 70));
            image.save(folder.filePath(QString::fromLatin1(name)), "PNG");
        }
        photo->openDirectory(folder.path());
        window->requestActivate();
        ready = QTest::qWaitForWindowActive(window) && QTest::qWaitFor([this] { return photo->settledEpoch() > 0u; }, 15000);
    }
    ~KeyWindow() { QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China)); }

    QObject* dialog(const char* name) const { return window->property(name).value<QObject*>(); }
    void mode(const char* name) const { QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QString::fromLatin1(name))); }
    QString mode() const { return window->property("workspaceMode").toString(); }
    void close(QObject* popup) const {
        QMetaObject::invokeMethod(popup, "close");
        QTRY_VERIFY(!popup->property("visible").toBool());
    }
    // 每个快捷键都从同一个状态开始：编辑模式、中间那张照片、没有调整、没有打开的工具和弹窗。
    void reset() const {
        for (const char* name : {"shortcutsDialog", "exportDialog", "batchExportDialog", "copyPasteScopeDialog"}) close(dialog(name));
        photo->setCropToolActive(false);
        photo->localTools()->deactivateTools();
        photo->localTools()->clearAllLocalMasks();
        photo->localTools()->setShowMaskOverlay(true);
        photo->resetAdjustments();
        photo->loupe()->setSplitCompareActive(false);
        photo->loupe()->setClippingWarningsEnabled(false);
        photo->loupe()->setFocusOverlayEnabled(false);
        photo->loupe()->setSoftProofEnabled(false);
        photo->workflow()->clearSelection();
        if (photo->currentFolderIndex() != 1) photo->openFolderPhoto(1);
        if (!photo->fitMode()) photo->toggleFitActual();
        mode("editing");
        window->setProperty("libraryDocked", true);
        window->setProperty("inspectorVisible", true);
        window->setProperty("infoVisible", false);
        QTRY_VERIFY_WITH_TIMEOUT(photo->settledEpoch() > 0u, 15000);
    }

    static void collectSections(QQuickItem* item, QVariantList& rows) {
        if (item->property("items").isValid() && item->property("titleText").isValid()) rows += item->property("items").toList();
        for (QQuickItem* child : item->childItems()) collectSections(child, rows);
    }
    // 快捷键窗口里的每一行：名称和按键。
    QList<std::pair<QString, QString>> rows() const {
        QVariantList items;
        collectSections(dialog("shortcutsDialog")->property("contentItem").value<QQuickItem*>(), items);
        QList<std::pair<QString, QString>> out;
        for (const QVariant& item : items) out.append({item.toMap().value(QStringLiteral("label")).toString(), item.toMap().value(QStringLiteral("keys")).toString()});
        return out;
    }

    QQmlApplicationEngine engine;
    QTemporaryDir folder;
    QList<QQmlError> warnings;
    QQuickWindow* window = nullptr;
    rawlab::DevelopController* photo = nullptr;
    bool ready = false;
};

}  // namespace

class WorkbenchShellTests : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> isolatedDataDir_;

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    void init() {
        isolatedDataDir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(isolatedDataDir_->isValid());
        qputenv("RAWLAB_DATA_DIR", isolatedDataDir_->path().toUtf8());
    }

    void cleanupTestCase() {
        qunsetenv("RAWLAB_DATA_DIR");
        isolatedDataDir_.reset();
    }

    void allQmlTrKeysHaveEnglishAndSixLocaleCoverage() {
        const QString qmlRoot = QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
                                    .filePath(QStringLiteral("RawLabLinux/Qml"));
        QRegularExpression rx(QStringLiteral("trKey\\(\"([^\"]+)\"\\)"));
        QSet<QString> keys;
        QDirIterator it(qmlRoot, {QStringLiteral("*.qml")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            QFile f(it.next());
            QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
            const QString content = QString::fromUtf8(f.readAll());
            auto matches = rx.globalMatch(content);
            while (matches.hasNext()) {
                keys.insert(matches.next().captured(1));
            }
        }
        QVERIFY2(keys.size() >= 35, qPrintable(QStringLiteral("Found only %1 QML trKey keys").arg(keys.size())));

        // Verify every single QML trKey translates cleanly across all 6 supported locales.
        const QLocale saved = QLocale();
        const QList<QLocale> locales = {
            QLocale::English, QLocale::German, QLocale::French,
            QLocale::Japanese, QLocale::Spanish, QLocale(QLocale::Chinese, QLocale::SimplifiedChineseScript, QLocale::China)
        };
        rawlab::DevelopController controller;
        for (const QLocale& loc : locales) {
            QLocale::setDefault(loc);
            const bool expectNoCjk = (loc.language() != QLocale::Chinese && loc.language() != QLocale::Japanese);
            for (const QString& key : keys) {
                const QString resolved = controller.trKey(key);
                QVERIFY2(!resolved.isEmpty(), qPrintable(key));
                if (expectNoCjk && containsCjk(key)) {
                    QVERIFY2(
                        !containsCjk(resolved),
                        qPrintable(QStringLiteral("Untranslated QML key in %1: %2 -> %3").arg(loc.name(), key, resolved))
                    );
                }
            }
        }
        QLocale::setDefault(saved);
    }

    void directoryOpenUncleanPathsAndPhotoSwitchResetParams() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        QDir baseDir(tempDir.path());
        QVERIFY(baseDir.mkdir(QStringLiteral("sub")));
        QVERIFY(baseDir.mkdir(QStringLiteral("empty")));

        const QString srcDng = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(QFile::exists(srcDng));
        const QString photoA = baseDir.filePath(QStringLiteral("01_alpha.dng"));
        const QString photoB = baseDir.filePath(QStringLiteral("02_beta.dng"));
        QVERIFY(QFile::copy(srcDng, photoA));
        QVERIFY(QFile::copy(srcDng, photoB));

        rawlab::DevelopController controller;
        controller.setPreviewLongEdge(256);

        // Open via uncleaned relative-style path (`sub/../02_beta.dng`) and verify index matches.
        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        const QString uncleanedB = baseDir.path() + QStringLiteral("/sub/../02_beta.dng");
        controller.openFile(uncleanedB);
        QCOMPARE(controller.currentFolderPath(), QDir::cleanPath(baseDir.absolutePath()));
        QCOMPARE(controller.folderPhotoNames(), QStringList({QStringLiteral("01_alpha.dng"), QStringLiteral("02_beta.dng")}));
        QCOMPARE(controller.currentFolderIndex(), 1);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));

        // Modify Photo B, then switch to Photo A: edits MUST reset cleanly and not bleed onto Photo A.
        controller.setExposureEv(1.5, false);
        controller.setContrast(0.4, false);
        controller.setSaturation(-0.5, false);
        QCOMPARE(controller.lightGroupModified(), true);
        QCOMPARE(controller.colorGroupModified(), true);

        frameSpy.clear();
        controller.openFolderPhoto(0);
        QCOMPARE(controller.currentFolderIndex(), 0);
        QCOMPARE(controller.fileName(), QStringLiteral("01_alpha.dng"));
        QCOMPARE(controller.exposureEv(), 0.0);
        QCOMPARE(controller.contrast(), 0.0);
        QCOMPARE(controller.saturation(), 0.0);
        QCOMPARE(controller.hasModifiedAdjustments(), false);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));

        // Open non-empty directory via openDirectory() and empty directory via openDirectory().
        frameSpy.clear();
        controller.openDirectory(baseDir.path());
        QCOMPARE(controller.currentFolderIndex(), 0);
        QVERIFY(controller.hasPhoto());
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));

        controller.openDirectory(baseDir.filePath(QStringLiteral("empty")));
        QCOMPARE(controller.hasPhoto(), false);
        QCOMPARE(controller.folderPhotoNames().size(), 0);
        QCOMPARE(controller.currentFolderIndex(), -1);
    }

    void gpuModeSwitchingAndRecovery() {
        const QString srcDng = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(QFile::exists(srcDng));

        rawlab::DevelopController controller;
        controller.setPreviewLongEdge(256);
        QCOMPARE(controller.gpuMode(), static_cast<int>(SONY2FUJI_GPU_AUTO));

        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        QSignalSpy errorSpy(&controller, &rawlab::DevelopController::loadFailed);

        controller.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        QCOMPARE(controller.gpuMode(), static_cast<int>(SONY2FUJI_GPU_OFF));

        controller.openFile(srcDng);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        QCOMPARE(controller.backendName(), QStringLiteral("CPU"));

        frameSpy.clear();
        errorSpy.clear();
        controller.setGpuMode(static_cast<int>(SONY2FUJI_GPU_FORCE));
        QTRY_VERIFY_WITH_TIMEOUT(frameSpy.count() > 0 || errorSpy.count() > 0, 15000);
        QVERIFY(controller.worker().waitForIdle(5000));
        if (errorSpy.count() > 0) {
            QVERIFY(!controller.errorMessage().isEmpty());
        } else {
            QCOMPARE(controller.backendName(), QStringLiteral("GLES"));
        }

        frameSpy.clear();
        controller.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        QVERIFY(controller.errorMessage().isEmpty());
        QCOMPARE(controller.backendName(), QStringLiteral("CPU"));
    }

    void canvasFailureBannerUsesLocalizedCopyAndRetryButton() {
        const QLocale savedLocale;
        const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(savedLocale); });
        QLocale::setDefault(QLocale(QLocale::German, QLocale::Germany));

        const QString fixture = QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
                                    .filePath(QStringLiteral("lutools/tests/fixtures/bayer-demosaic.dng"));
        QVERIFY2(QFileInfo::exists(fixture), qPrintable(fixture));
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString photoPath = tempDir.filePath(QStringLiteral("banner.dng"));
        const QString movedPath = tempDir.filePath(QStringLiteral("moved.dng"));
        QVERIFY(QFile::copy(fixture, photoPath));

        QQmlApplicationEngine engine;
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto* controller = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(controller != nullptr);
        controller->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        controller->setPreviewLongEdge(256);
        controller->openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > 0u && !controller->busy(), 15000);

        const auto findVisibleTextItem = [&](auto&& self, QQuickItem* root, const QString& expected) -> QQuickItem* {
            if (root == nullptr || !root->isVisible()) return nullptr;
            const QVariant prop = root->property("text");
            if (prop.isValid() && prop.toString() == expected) return root;
            for (QQuickItem* child : root->childItems()) {
                if (QQuickItem* found = self(self, child, expected)) return found;
            }
            return nullptr;
        };
        const auto findVisibleByName = [&](auto&& self, QQuickItem* root, const QString& name) -> QQuickItem* {
            if (root == nullptr || !root->isVisible()) return nullptr;
            if (root->objectName() == name) return root;
            for (QQuickItem* child : root->childItems()) {
                if (QQuickItem* found = self(self, child, name)) return found;
            }
            return nullptr;
        };

        QVERIFY(QFile::rename(photoPath, movedPath));
        controller->setExposureEv(0.4, false);
        QTRY_VERIFY_WITH_TIMEOUT(!controller->busy() && !controller->errorMessage().isEmpty(), 15000);

        const QString expectedNotice = controller->trKey(QStringLiteral("预览未更新"));
        const QString expectedRetry = controller->trKey(QStringLiteral("重试"));
        QVERIFY(expectedNotice != QStringLiteral("预览未更新"));
        QVERIFY(expectedRetry != QStringLiteral("重试"));

        // 横幅只显示本地化的“预览未更新”与“重试”按钮，不把英文底层错误直接展示给用户。
        QVERIFY2(findVisibleTextItem(findVisibleTextItem, window->contentItem(), controller->errorMessage()) == nullptr,
                 qPrintable(QStringLiteral("Raw error was shown on canvas: ") + controller->errorMessage()));
        QVERIFY2(findVisibleTextItem(findVisibleTextItem, window->contentItem(), expectedNotice) != nullptr,
                 qPrintable(QStringLiteral("Missing localized notice: ") + expectedNotice));

        auto* retryButton = findVisibleByName(findVisibleByName, window->contentItem(), QStringLiteral("canvasErrorRetryButton"));
        QVERIFY2(retryButton != nullptr, "Missing visible canvasErrorRetryButton");
        QCOMPARE(retryButton->property("text").toString(), expectedRetry);

        QVERIFY(QFile::rename(movedPath, photoPath));
        const uint64_t settledBefore = controller->settledEpoch();
        QVERIFY(QMetaObject::invokeMethod(retryButton, "click"));
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > settledBefore && !controller->busy(), 15000);
        QVERIFY(controller->errorMessage().isEmpty());
        QVERIFY(!retryButton->isVisible());

        // 没有失败提示时点到重试，不能额外重启一次显影。
        const uint64_t epochBeforeNoop = controller->currentParamEpoch();
        controller->retryPreview();
        QCOMPARE(controller->currentParamEpoch(), epochBeforeNoop);
    }

    // 打开时文件不在（网络盘断开、卡被拔出），回来后点“重试”：保存过的调整要读回来，不能被盖掉。
    void retryAfterTheMissingPhotoIsBackKeepsItsSavedEdits() {
        const QString data = isolatedDataDir_->path();
        const QString photo = QDir(data).filePath(QStringLiteral("gone.dng"));
        const QString away = QDir(data).filePath(QStringLiteral("away.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photo));
        const auto stored = [&] {
            rawlab::EditStoreBridge store;
            store.setDataDir(data);
            rawlab::DarkroomState state;
            (void)store.loadPhotoEdit(photo, rawlab::CatalogRepository{}, state);
            return state.params;
        };
        {
            rawlab::EditStoreBridge store;
            store.setDataDir(data);
            rawlab::DarkroomState state;
            state.params.exposureEv = 1.5f;
            QVERIFY(store.savePhotoEdit(photo, state, false));
        }
        QVERIFY(QFile::rename(photo, away));

        QQmlApplicationEngine engine;
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto* controller = window->property("controller").value<rawlab::DevelopController*>();
        controller->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        controller->setPreviewLongEdge(256);
        controller->openFile(photo);
        QTRY_VERIFY_WITH_TIMEOUT(!controller->busy() && !controller->errorMessage().isEmpty(), 15000);

        // 从没有过画面，不能说成“预览未更新”；原因停在横幅上就能看到。
        auto* banner = window->findChild<QQuickItem*>(QStringLiteral("canvasErrorBanner"));
        auto* text = window->findChild<QQuickItem*>(QStringLiteral("canvasErrorText"));
        QVERIFY(banner != nullptr && text != nullptr && banner->isVisible());
        QCOMPARE(text->property("text").toString(), controller->trKey(QStringLiteral("操作失败")));
        QTest::mouseMove(window, banner->mapToScene(QPointF(20, banner->height() / 2)).toPoint());
        const auto tip = [&](const char* name) { return QQmlProperty::read(banner, QString::fromLatin1(name), qmlContext(banner)); };
        QTRY_VERIFY(tip("ToolTip.visible").toBool());
        QCOMPARE(tip("ToolTip.text").toString(), controller->errorMessage());

        // 没有画面时拖过滑块，也不能在重试时盖掉保存过的内容。
        controller->setContrast(0.3, false);
        QTRY_VERIFY_WITH_TIMEOUT(!controller->busy() && !controller->errorMessage().isEmpty(), 15000);
        QVERIFY(QFile::rename(away, photo));
        controller->retryPreview();
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > 0u && !controller->busy(), 15000);
        QVERIFY(controller->errorMessage().isEmpty());
        QCOMPARE(controller->exposureEv(), 1.5);
        QCOMPARE(stored().exposureEv, 1.5f);

        controller->setContrast(0.2, false);
        QVERIFY(controller->flushPendingSave());
        QCOMPARE(stored().exposureEv, 1.5f);
        QCOMPARE(stored().contrast, 0.2f);
    }

    // 打开时文件不在，后来文件回来了但用户没按“重试”：任何保存入口都不能把没读到的已保存调整盖掉，且状态栏要说明原因。
    void missingPhotoComingBackNeverOverwritesUnreadEditsWithoutRetry() {
        const QLocale savedLocale;
        const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(savedLocale); });
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));

        const QString data = isolatedDataDir_->path();
        const QString photo = QDir(data).filePath(QStringLiteral("gone-save.dng"));
        const QString away = QDir(data).filePath(QStringLiteral("away-save.dng"));
        const QString other = QDir(data).filePath(QStringLiteral("other-save.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photo));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), other));

        const auto seedSavedEdits = [&] {
            rawlab::EditStoreBridge store;
            store.setDataDir(data);
            rawlab::DarkroomState state;
            state.params.exposureEv = 1.5f;
            QVERIFY(store.savePhotoEdit(photo, state, false));
        };
        const auto stored = [&] {
            rawlab::EditStoreBridge store;
            store.setDataDir(data);
            rawlab::DarkroomState state;
            (void)store.loadPhotoEdit(photo, rawlab::CatalogRepository{}, state);
            return state.params;
        };
        seedSavedEdits();

        QQmlApplicationEngine engine;
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto* controller = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(controller != nullptr);
        controller->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        controller->setPreviewLongEdge(256);

        const QString expectedReason = controller->trKey(QStringLiteral("无法读取已保存的调整，原有记录未被覆盖。"));
        QVERIFY(expectedReason != QStringLiteral("无法读取已保存的调整，原有记录未被覆盖。"));
        const auto shownStatus = [&] {
            const QQuickItem* item = findVisibleItem(window->contentItem(), QStringLiteral("persistenceStatusLabel"));
            return item == nullptr ? QString() : item->property("text").toString();
        };

        // 先在真实存在的另一张照片上准备好剪贴板和用户预设，供粘贴和预设路径使用。
        controller->openFile(other);
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > 0u && !controller->busy(), 15000);
        controller->setHighlights(-0.4, false);
        QVERIFY(controller->workflow()->copyCurrentAdjustments({}));
        QVERIFY(controller->workflow()->saveCurrentAsPreset(QStringLiteral("UnreadGuardPreset"), {}, true));
        QCOMPARE(controller->workflow()->presetCount(), 1);
        const QString presetId = controller->workflow()->userPresets().constFirst().toMap().value(QStringLiteral("id")).toString();
        QVERIFY(!presetId.isEmpty());
        QVERIFY(controller->flushPendingSave());

        const auto openWhileMissingThenRestoreFile = [&] {
            if (QFileInfo::exists(photo)) {
                QVERIFY(QFile::rename(photo, away));
            }
            controller->setAutoSaveTimerEnabled(true);
            controller->openFile(photo);
            QTRY_VERIFY_WITH_TIMEOUT(!controller->busy() && !controller->errorMessage().isEmpty(), 15000);
            QCOMPARE(controller->saveStatusText(), QString());
            QVERIFY(QFile::rename(away, photo));
        };

        // 1. 滑块（自动保存计时器 + flushPendingSave）
        openWhileMissingThenRestoreFile();
        controller->setContrast(0.3, false);
        QTRY_COMPARE_WITH_TIMEOUT(shownStatus(), expectedReason, 3000);
        QVERIFY(!controller->flushPendingSave());
        QCOMPARE(shownStatus(), expectedReason);
        QCOMPARE(stored().exposureEv, 1.5f);
        QCOMPARE(stored().contrast, 0.0f);

        // 2. 预设
        openWhileMissingThenRestoreFile();
        QVERIFY(controller->workflow()->applyPresetToCurrent(presetId));
        QTRY_COMPARE_WITH_TIMEOUT(shownStatus(), expectedReason, 3000);
        QVERIFY(!controller->flushPendingSave());
        QCOMPARE(stored().exposureEv, 1.5f);
        QCOMPARE(stored().highlights, 0.0f);

        // 3. 粘贴
        openWhileMissingThenRestoreFile();
        QVERIFY(controller->workflow()->pasteToCurrentPhoto());
        QTRY_COMPARE_WITH_TIMEOUT(shownStatus(), expectedReason, 3000);
        QVERIFY(!controller->flushPendingSave());
        QCOMPARE(stored().exposureEv, 1.5f);
        QCOMPARE(stored().highlights, 0.0f);

        // 4. 撤销（文件回来前先走两步，回来后点撤销）
        QVERIFY(QFile::rename(photo, away));
        controller->setAutoSaveTimerEnabled(false);
        controller->openFile(photo);
        QTRY_VERIFY_WITH_TIMEOUT(!controller->busy() && !controller->errorMessage().isEmpty(), 15000);
        controller->setContrast(0.25, false);
        controller->setContrast(0.5, false);
        QVERIFY(QFile::rename(away, photo));
        controller->setAutoSaveTimerEnabled(true);
        controller->undo();
        QTRY_COMPARE_WITH_TIMEOUT(shownStatus(), expectedReason, 3000);
        QVERIFY(!controller->flushPendingSave());
        QCOMPARE(stored().exposureEv, 1.5f);
        QCOMPARE(stored().contrast, 0.0f);

        // 5. 重置全部调整（绝对不能把磁盘上未读入的记录删掉）
        openWhileMissingThenRestoreFile();
        controller->setAutoSaveTimerEnabled(false);
        controller->setContrast(0.4, false);
        controller->resetAdjustments();
        QCOMPARE(shownStatus(), expectedReason);
        QCOMPARE(stored().exposureEv, 1.5f);

        // 6. Agent IPC apply_edits
        QTemporaryDir ipcDir(QStringLiteral("/tmp/rl-p1-XXXXXX"));
        QVERIFY(ipcDir.isValid());
        openWhileMissingThenRestoreFile();
        auto* agent = controller->agent();
        QVERIFY(agent->startIpcServer(ipcDir.path(), QStringLiteral("win-unread")));
        const QJsonObject rpcReply = callRpcPumpingEvents(
            agent->endpointPath(),
            agent->bearerToken(),
            QStringLiteral("apply_edits"),
            QJsonObject{
                {QStringLiteral("session_id"), QStringLiteral("s-unread")},
                {QStringLiteral("changes"), QJsonObject{{QStringLiteral("light.exposure"), -0.8}}},
                {QStringLiteral("provenance"), QJsonObject{
                    {QStringLiteral("source_kind"), QStringLiteral("agent_mcp")},
                    {QStringLiteral("source_note"), QStringLiteral("Unread guard test")},
                }},
            },
            1
        );
        QVERIFY(rpcReply.contains(QStringLiteral("error")));
        QCOMPARE(shownStatus(), expectedReason);
        QCOMPARE(stored().exposureEv, 1.5f);
        agent->stopIpcServer();

        // 7. 切换照片
        openWhileMissingThenRestoreFile();
        controller->setAutoSaveTimerEnabled(false);
        controller->setContrast(0.35, false);
        controller->openFile(other);
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > 0u && !controller->busy(), 15000);
        QCOMPARE(stored().exposureEv, 1.5f);
        QCOMPARE(stored().contrast, 0.0f);

        // 画面恢复后提示和“重试”仍在；重试读回原来的调整，之后的修改正常保存。
        openWhileMissingThenRestoreFile();
        controller->setContrast(0.3, false);
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > 0u && !controller->busy(), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(shownStatus(), expectedReason, 3000);
        QQuickItem* retry = nullptr;
        QTRY_VERIFY((retry = findVisibleItem(window->contentItem(), QStringLiteral("canvasErrorRetryButton"))) != nullptr);
        const QQuickItem* reason = findVisibleItem(window->contentItem(), QStringLiteral("canvasErrorText"));
        QVERIFY(reason != nullptr);
        QCOMPARE(reason->property("text").toString(), expectedReason);
        QVERIFY(QMetaObject::invokeMethod(retry, "click"));
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > 0u && !controller->busy(), 15000);
        QVERIFY(controller->errorMessage().isEmpty());
        QCOMPARE(controller->exposureEv(), 1.5);
        QCOMPARE(controller->contrast(), 0.0);
        controller->setHighlights(-0.2, false);
        QVERIFY(controller->flushPendingSave());
        QCOMPARE(stored().exposureEv, 1.5f);
        QCOMPARE(stored().highlights, -0.2f);
        seedSavedEdits();

        // 8. 关闭窗口（控制器析构时冲刷未保存修改）
        QVERIFY(QFile::rename(photo, away));
        {
            rawlab::DevelopController closingCtrl;
            closingCtrl.setDataDir(data);
            closingCtrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
            closingCtrl.setPreviewLongEdge(256);
            closingCtrl.setAutoSaveTimerEnabled(false);
            closingCtrl.openFile(photo);
            QTRY_VERIFY_WITH_TIMEOUT(!closingCtrl.busy() && !closingCtrl.errorMessage().isEmpty(), 15000);
            QVERIFY(QFile::rename(away, photo));
            closingCtrl.setContrast(0.45, false);
        }
        QCOMPARE(stored().exposureEv, 1.5f);
        QCOMPARE(stored().contrast, 0.0f);
    }

    // 导出进行中和导出完成后：普通“已保存”不能盖住导出状态，但保存失败必须优先显示。
    void failedSaveWinsOverExportingAndExportCompleteWhileOrdinarySaveDoesNot() {
        const QLocale savedLocale;
        const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(savedLocale); });
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));

        const QString data = isolatedDataDir_->path();
        const QString photo = QDir(data).filePath(QStringLiteral("export-save.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photo));

        QQmlApplicationEngine engine;
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto* controller = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(controller != nullptr);
        controller->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        controller->setPreviewLongEdge(256);
        controller->setAutoSaveTimerEnabled(false);

        const auto shownStatus = [&] {
            const QQuickItem* item = findVisibleItem(window->contentItem(), QStringLiteral("persistenceStatusLabel"));
            return item == nullptr ? QString() : item->property("text").toString();
        };
        const QString expectedSaved = controller->trKey(QStringLiteral("已保存"));
        const QString expectedExporting = controller->trKey(QStringLiteral("正在导出…"));
        const QString expectedExportDone = controller->trKey(QStringLiteral("导出完成"));

        controller->openFile(photo);
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > 0u && !controller->busy(), 15000);
        controller->setExposureEv(0.3, false);
        QVERIFY(controller->flushPendingSave());
        QCOMPARE(controller->saveStatusText(), expectedSaved);
        QCOMPARE(shownStatus(), expectedSaved);

        for (int i = 0; i < 3; ++i) {
            controller->startExport(QDir(data).filePath(QStringLiteral("exp-%1.tif").arg(i)),
                                    1, 0, 92, 0, 0, 0, false, false);
        }
        QVERIFY(controller->exporting());
        QCOMPARE(controller->saveStatusText(), expectedSaved);
        QTRY_COMPARE(shownStatus(), expectedExporting);

        const QString editsDir = QDir(data).filePath(QStringLiteral("Edits"));
        const auto restorePerms = qScopeGuard([&] {
            ::chmod(editsDir.toUtf8().constData(), 0700);
            for (const QString& entry : QDir(editsDir).entryList(QDir::Files | QDir::Hidden)) {
                ::chmod(QDir(editsDir).filePath(entry).toUtf8().constData(), 0600);
            }
        });
        for (const QString& entry : QDir(editsDir).entryList(QDir::Files | QDir::Hidden)) {
            ::chmod(QDir(editsDir).filePath(entry).toUtf8().constData(), 0400);
        }
        QCOMPARE(::chmod(editsDir.toUtf8().constData(), 0500), 0);

        controller->setContrast(0.25, false);
        QVERIFY(!controller->flushPendingSave());
        const QString failedSaveText = controller->saveStatusText();
        QVERIFY(!failedSaveText.isEmpty());
        QVERIFY(failedSaveText != expectedSaved);

        // 保存失败必须压过“正在导出…”与“导出完成”。
        QVERIFY(controller->exporting());
        QCOMPARE(shownStatus(), failedSaveText);

        QTRY_VERIFY_WITH_TIMEOUT(!controller->exporting(), 20000);
        QVERIFY(controller->exportStatusMessage().startsWith(expectedExportDone));
        QCOMPARE(shownStatus(), failedSaveText);

        // 恢复可写并保存成功后，再进行导出时，普通“已保存”不能压过“正在导出…”或“导出完成”。
        QCOMPARE(::chmod(editsDir.toUtf8().constData(), 0700), 0);
        for (const QString& entry : QDir(editsDir).entryList(QDir::Files | QDir::Hidden)) {
            ::chmod(QDir(editsDir).filePath(entry).toUtf8().constData(), 0600);
        }
        QVERIFY(controller->flushPendingSave());
        QCOMPARE(controller->saveStatusText(), expectedSaved);

        controller->startExport(QDir(data).filePath(QStringLiteral("exp-ok.jpg")),
                                0, 0, 90, 0, 256, 0, false, false);
        QTRY_VERIFY_WITH_TIMEOUT(!controller->exporting(), 15000);
        QCOMPARE(controller->saveStatusText(), expectedSaved);
        QVERIFY(shownStatus().startsWith(expectedExportDone));
    }

    void qmlWorkbenchTopologyPhotoOpenAndResponsiveCollapse() {
        QQmlApplicationEngine engine;
        QList<QQmlError> qmlWarnings;
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, this,
                         [&qmlWarnings](const QList<QQmlError>& warnings) {
                             qmlWarnings.append(warnings);
                         });

        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Failed to load RawLabLinux Main.qml");
        QVERIFY2(qmlWarnings.isEmpty(),
                 qPrintable(qmlWarnings.isEmpty() ? QString() : qmlWarnings.first().toString()));

        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        QCOMPARE(window->width(), 1440);
        QCOMPARE(window->height(), 920);
        QCOMPARE(window->minimumWidth(), 1000);
        QCOMPARE(window->minimumHeight(), 680);

        auto* menuBar = window->findChild<QQuickItem*>(QStringLiteral("menuBarRow"));
        auto* toolbar = window->findChild<QQuickItem*>(QStringLiteral("toolbarRow"));
        auto* statusBar = window->findChild<QQuickItem*>(QStringLiteral("statusBarRow"));
        auto* libraryDock = window->findChild<QQuickItem*>(QStringLiteral("libraryDock"));
        auto* inspectorDock = window->findChild<QQuickItem*>(QStringLiteral("inspectorDock"));
        auto* gpuCombo = window->findChild<QQuickItem*>(QStringLiteral("gpuModeCombo"));
        QVERIFY(menuBar != nullptr);
        QVERIFY(toolbar != nullptr);
        QVERIFY(statusBar != nullptr);
        QVERIFY(libraryDock != nullptr);
        QVERIFY(inspectorDock != nullptr);
        QVERIFY(gpuCombo != nullptr);
        QCOMPARE(qRound(menuBar->height()), 28);
        QCOMPARE(qRound(toolbar->height()), 48);
        QCOMPARE(qRound(statusBar->height()), 40);
        QCOMPARE(qRound(libraryDock->width()), 232);
        QCOMPARE(window->property("compactLayout").toBool(), false);
        QCOMPARE(window->property("showDockedLibrary").toBool(), true);
        QCOMPARE(window->property("showOverlayLibrary").toBool(), false);

        // Open a real fixture photo and verify right inspector dock & live ParameterRow sync.
        auto* controller = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(controller != nullptr);
        controller->setPreviewLongEdge(256);
        QSignalSpy frameSpy(controller, &rawlab::DevelopController::frameReady);
        controller->openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller->worker().waitForIdle(5000));
        QCoreApplication::processEvents();

        QCOMPARE(window->property("showInspectorDock").toBool(), true);
        QCOMPARE(qRound(inspectorDock->width()), 304);

        // Programmatic gpuMode update must keep StatusBar gpuCombo synchronized.
        controller->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        QCoreApplication::processEvents();
        QCOMPARE(gpuCombo->property("currentIndex").toInt(), 1);
        controller->setGpuMode(static_cast<int>(SONY2FUJI_GPU_AUTO));
        QCoreApplication::processEvents();
        QCOMPARE(gpuCombo->property("currentIndex").toInt(), 0);

        // Verify compact breakpoint (< 1180 px): drawer stays CLOSED by default (unobstructed canvas),
        // inspector locks to 280 px, and explicit toggleLibrary() opens/closes overlay drawer cleanly.
        window->setWidth(1040);
        window->setHeight(740);
        QCoreApplication::processEvents();
        QCOMPARE(window->property("compactLayout").toBool(), true);
        QCOMPARE(qRound(window->property("effectiveInspectorWidth").toReal()), 280);
        QCOMPARE(qRound(inspectorDock->width()), 280);
        QCOMPARE(window->property("showDockedLibrary").toBool(), false);
        QCOMPARE(window->property("showOverlayLibrary").toBool(), false);

        QVERIFY(QMetaObject::invokeMethod(window, "toggleLibrary"));
        QCOMPARE(window->property("showOverlayLibrary").toBool(), true);
        QVERIFY(QMetaObject::invokeMethod(window, "toggleLibrary"));
        QCOMPARE(window->property("showOverlayLibrary").toBool(), false);

        // Widening back >= 1180 px restores docked library automatically.
        window->setWidth(1440);
        window->setHeight(920);
        QCoreApplication::processEvents();
        QCOMPARE(window->property("compactLayout").toBool(), false);
        QCOMPARE(window->property("showDockedLibrary").toBool(), true);

        // Verify Editing -> Selection -> Preview -> Editing mode transitions.
        QVERIFY(QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("selection"))));
        QCOMPARE(window->property("workspaceMode").toString(), QStringLiteral("selection"));
        QCOMPARE(window->property("showInspectorDock").toBool(), false);

        QVERIFY(QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("preview"))));
        QCOMPARE(window->property("workspaceMode").toString(), QStringLiteral("preview"));
        QCOMPARE(window->property("showDockedLibrary").toBool(), false);
        QCOMPARE(window->property("showInspectorDock").toBool(), false);

        QVERIFY(QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("editing"))));
        QCOMPARE(window->property("workspaceMode").toString(), QStringLiteral("editing"));
        QCOMPARE(window->property("showInspectorDock").toBool(), true);

        // Verify ProcessingPopup is modal (dismisses cleanly without click-through) and ExportDialog has editable longEdgeSpin.
        auto* processingPopup = inspectorDock->findChild<QObject*>(QStringLiteral("processingPopup"));
        QVERIFY(processingPopup != nullptr);
        QCOMPARE(processingPopup->property("modal").toBool(), true);
        auto* exportDialog = window->property("exportDialog").value<QObject*>();
        QVERIFY(exportDialog != nullptr);
        QVERIFY(exportDialog->findChild<QObject*>(QStringLiteral("exportLongEdgeSpin")) != nullptr);

        // 拖动两侧的分隔条改变面板宽度，不会超出各自的范围。
        const auto drag = [window](const char* splitter, int distance) {
            auto* item = window->findChild<QQuickItem*>(QString::fromLatin1(splitter));
            QVERIFY2(item != nullptr, splitter);
            const QPoint from = item->mapToScene(QPointF(item->width() / 2, 300)).toPoint();
            QTest::mousePress(window, Qt::LeftButton, {}, from);
            for (int step = 1; step <= 4; ++step) QTest::mouseMove(window, from + QPoint(distance * step / 4, 0));
            QTest::mouseRelease(window, Qt::LeftButton, {}, from + QPoint(distance, 0));
            QTest::qWait(30);  // 布局在下一帧更新
        };
        drag("librarySplitter", 40);
        QCOMPARE(qRound(libraryDock->width()), 272);
        drag("librarySplitter", -300);
        QCOMPARE(qRound(libraryDock->width()), 200);
        drag("inspectorSplitter", -30);
        QCOMPARE(qRound(inspectorDock->width()), 334);
        drag("inspectorSplitter", -300);
        QCOMPARE(qRound(inspectorDock->width()), 360);

        QVERIFY2(qmlWarnings.isEmpty(),
                 qPrintable(qmlWarnings.isEmpty() ? QString() : qmlWarnings.first().toString()));
    }

    // 导出与批量导出窗口在 6 种语言下都不能出现标签文字溢出压到右侧控件、或同行控件重叠/越界。
    void exportDialogsDoNotOverlapLabelsInAnyLocale() {
        const QString dumpDir = qEnvironmentVariable("RAWLAB_DUMP_EXPORT_SHEETS").trimmed();
        if (!dumpDir.isEmpty()) {
            QVERIFY(QDir().mkpath(dumpDir));
        }
        const QStringList locales = {
            QStringLiteral("zh_CN"), QStringLiteral("en_US"), QStringLiteral("ja_JP"),
            QStringLiteral("fr_FR"), QStringLiteral("de_DE"), QStringLiteral("es_ES")
        };
        QStringList failures;

        const auto checkDialogLayout = [&](QQuickWindow* window, QObject* popup, const QString& tag) {
            auto* content = popup->property("contentItem").value<QQuickItem*>();
            QVERIFY2(content != nullptr, qPrintable(tag));
            const QRectF contentScene(content->mapToScene(QPointF(0, 0)), QSizeF(content->width(), content->height()));
            int checkedTexts = 0;

            std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
                if (!item || !item->isVisible()) return;
                if (item->inherits("QQuickText")
                    && item->property("elide").toInt() == static_cast<int>(Qt::ElideNone)) {
                    const QString txt = item->property("text").toString();
                    if (!txt.isEmpty()) {
                        ++checkedTexts;
                        const qreal textW = item->property("contentWidth").toReal();
                        const qreal availW = item->width() - item->property("leftPadding").toReal()
                                             - item->property("rightPadding").toReal();
                        if (textW > availW + 1.5) {
                            failures << QStringLiteral("%1: text '%2' overflows box (%3 > %4)")
                                            .arg(tag, txt).arg(textW, 0, 'f', 1).arg(availW, 0, 'f', 1);
                        }
                    }
                } else if (item->inherits("QQuickTextInput") && item->parentItem()
                           && item->parentItem()->inherits("QQuickSpinBox")) {
                    const QString txt = item->property("text").toString();
                    if (!txt.isEmpty()) {
                        ++checkedTexts;
                        const qreal textW = item->property("contentWidth").toReal();
                        const qreal availW = item->width() - item->property("leftPadding").toReal()
                                             - item->property("rightPadding").toReal();
                        if (textW > availW + 1.5) {
                            failures << QStringLiteral("%1: spin input '%2' overflows box (%3 > %4)")
                                            .arg(tag, txt).arg(textW, 0, 'f', 1).arg(availW, 0, 'f', 1);
                        }
                    }
                }
                const QString cls = QString::fromLatin1(item->metaObject()->className());
                if (cls.contains(QStringLiteral("LinearLayout")) || cls.contains(QStringLiteral("RowLayout"))) {
                    QList<QQuickItem*> visible;
                    for (QQuickItem* child : item->childItems()) {
                        if (child && child->isVisible() && child->width() > 0.5 && child->height() > 0.5) {
                            visible.push_back(child);
                        }
                    }
                    // 检查同一水平行内的子项是否互相重叠或超出弹窗右边界。
                    for (int i = 0; i < visible.size(); ++i) {
                        const QRectF a(visible[i]->mapToScene(QPointF(0, 0)), QSizeF(visible[i]->width(), visible[i]->height()));
                        if (a.right() > contentScene.right() + 2.0) {
                            failures << QStringLiteral("%1: child '%2' overflows dialog right (%3 > %4)")
                                            .arg(tag, visible[i]->property("text").toString().isEmpty()
                                                          ? QString::fromLatin1(visible[i]->metaObject()->className())
                                                          : visible[i]->property("text").toString())
                                            .arg(a.right(), 0, 'f', 1).arg(contentScene.right(), 0, 'f', 1);
                        }
                        for (int j = i + 1; j < visible.size(); ++j) {
                            const QRectF b(visible[j]->mapToScene(QPointF(0, 0)), QSizeF(visible[j]->width(), visible[j]->height()));
                            const qreal yOverlap = std::min(a.bottom(), b.bottom()) - std::max(a.top(), b.top());
                            const qreal xOverlap = std::min(a.right(), b.right()) - std::max(a.left(), b.left());
                            if (yOverlap > 2.0 && xOverlap > 1.0) {
                                failures << QStringLiteral("%1: sibling overlap (%2 vs %3)")
                                                .arg(tag, QString::fromLatin1(visible[i]->metaObject()->className()),
                                                     QString::fromLatin1(visible[j]->metaObject()->className()));
                            }
                        }
                    }
                }
                for (QQuickItem* child : item->childItems()) walk(child);
            };
            walk(content);
            QVERIFY2(checkedTexts >= 8, qPrintable(QStringLiteral("%1: expected >= 8 text items, got %2 (content=%3 vis=%4 kids=%5)")
                .arg(tag).arg(checkedTexts).arg(QString::fromLatin1(content->metaObject()->className()))
                .arg(content->isVisible()).arg(content->childItems().size())));
            Q_UNUSED(window);
        };

        const auto dumpPopup = [&](QQuickWindow* window, QObject* popup, const QString& fileName) {
            if (dumpDir.isEmpty()) return;
            auto* bg = popup->property("background").value<QQuickItem*>();
            QQuickItem* target = bg ? bg : popup->property("contentItem").value<QQuickItem*>();
            if (!target) return;
            const QImage frame = window->grabWindow();
            if (frame.isNull()) return;
            const qreal dpr = frame.devicePixelRatio();
            const QPointF topLeft = target->mapToScene(QPointF(0, 0));
            const QRect crop(
                std::max(0, static_cast<int>(std::floor((topLeft.x() - 12.0) * dpr))),
                std::max(0, static_cast<int>(std::floor((topLeft.y() - 12.0) * dpr))),
                std::min(frame.width(), static_cast<int>(std::ceil((target->width() + 24.0) * dpr))),
                std::min(frame.height(), static_cast<int>(std::ceil((target->height() + 24.0) * dpr)))
            );
            const QRect bounded = crop.intersected(frame.rect());
            if (!bounded.isEmpty()) {
                QVERIFY(frame.copy(bounded).save(QDir(dumpDir).filePath(fileName)));
            }
        };

        for (const QString& locale : locales) {
            KeyWindow w(locale);
            QVERIFY2(w.window && w.ready, qPrintable(locale));
            w.window->resize(1280, 820);
            QCoreApplication::processEvents();

            QObject* exportDlg = w.dialog("exportDialog");
            QVERIFY(exportDlg != nullptr);
            exportDlg->setProperty("exportFormat", 0);
            exportDlg->setProperty("limitLongEdge", false);
            QVERIFY(QMetaObject::invokeMethod(exportDlg, "open"));
            QTRY_VERIFY(exportDlg->property("opened").toBool());
            QTest::qWait(40);
            checkDialogLayout(w.window, exportDlg, QStringLiteral("ExportDialog[%1/jpeg]").arg(locale));
            dumpPopup(w.window, exportDlg, QStringLiteral("export-%1.png").arg(locale));

            exportDlg->setProperty("exportFormat", 1);
            exportDlg->setProperty("limitLongEdge", true);
            exportDlg->setProperty("longEdgePx", 2048);
            QTest::qWait(40);
            checkDialogLayout(w.window, exportDlg, QStringLiteral("ExportDialog[%1/tiff+edge]").arg(locale));
            dumpPopup(w.window, exportDlg, QStringLiteral("export-edge-%1.png").arg(locale));
            exportDlg->setProperty("longEdgePx", 65500);
            QTest::qWait(20);
            checkDialogLayout(w.window, exportDlg, QStringLiteral("ExportDialog[%1/tiff+edge65500]").arg(locale));
            w.close(exportDlg);

            w.photo->workflow()->selectAllVisible();
            QObject* batchDlg = w.dialog("batchExportDialog");
            QVERIFY(batchDlg != nullptr);
            batchDlg->setProperty("exportFormat", 0);
            batchDlg->setProperty("limitLongEdge", false);
            QVERIFY(QMetaObject::invokeMethod(batchDlg, "open"));
            QTRY_VERIFY(batchDlg->property("opened").toBool());
            QTest::qWait(40);
            checkDialogLayout(w.window, batchDlg, QStringLiteral("BatchExportDialog[%1/jpeg]").arg(locale));
            dumpPopup(w.window, batchDlg, QStringLiteral("batch-%1.png").arg(locale));

            batchDlg->setProperty("exportFormat", 1);
            batchDlg->setProperty("limitLongEdge", true);
            QTest::qWait(40);
            checkDialogLayout(w.window, batchDlg, QStringLiteral("BatchExportDialog[%1/tiff+edge]").arg(locale));
            w.close(batchDlg);
        }

        QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QLatin1Char('\n'))));
    }

    // 把快捷键窗口里写的每个按键真的按一遍，看做的是不是写的那件事。新增一行却没写检查也算失败。
    void everyListedShortcutDoesWhatItSays() {
        KeyWindow w;
        QVERIFY(w.window && w.ready);
        QObject::disconnect(&w.engine, &QQmlEngine::quit, nullptr, nullptr);
        QSignalSpy quit(&w.engine, &QQmlEngine::quit);
        QHash<QString, KeyEffect> effects = viewEffects(w);
        effects.insert(editEffects(w));
        effects.insert(QStringLiteral("退出"), {[&] { return quit.size() > 0; }, true, [&] { quit.clear(); }});
        int pressed = 0;
        for (const auto& [label, keys] : w.rows()) {
            // 一行写了好几个动作的单独检查。
            if (QStringList{QStringLiteral("[ ] / { }"), QStringLiteral("Alt+0 – Alt+5"), QStringLiteral("P / X / U"), QStringLiteral("6 – 9")}.contains(keys)) continue;
            QVERIFY2(effects.contains(label), qPrintable(label));
            const KeyEffect effect = effects.value(label);
            for (const QString& key : keys.split(QStringLiteral(" / "))) {
                const QByteArray where = (label + QStringLiteral(": ") + key).toUtf8();
                w.reset();
                if (effect.prepare) effect.prepare();
                QVERIFY2(effect.observe() != effect.expected, where.constData());
                send(w.window, key);
                QTRY_VERIFY2(effect.observe() == effect.expected, where.constData());
                ++pressed;
            }
        }
        QVERIFY(pressed >= 40);
        w.reset();
        if (QObject* camera = w.window->findChild<QObject*>(QStringLiteral("cameraWorkspace"))) w.close(camera);
        QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
    }

    // 菜单、工具栏提示里的按键要和快捷键窗口一致。
    void menusAndTooltipsShowTheSameKeys() {
        KeyWindow w;
        QVERIFY(w.window && w.ready);
        QHash<QString, QString> labelOfKey;
        for (const auto& [label, keys] : w.rows()) {
            for (const QString& key : keys.split(QStringLiteral(" / "))) labelOfKey.insert(key, label);
        }
        int checked = 0;
        const auto check = [&](const QString& text, const QString& key) {
            const QString label = labelOfKey.value(key);
            QVERIFY2(!label.isEmpty() && (text.contains(label) || label.contains(text)), qPrintable(text + QStringLiteral(": ") + key));
            ++checked;
        };
        for (const QObject* object : w.window->findChildren<QObject*>()) {
            const QString hint = object->property("shortcutHint").toString();
            if (!hint.isEmpty() && object->objectName() != QLatin1String("shortcutsMenuItem")) {
                check(object->property("text").toString().remove(QStringLiteral("…")), hint);
            }
            for (const char* name : {"tooltipText", "text"}) {
                static const QRegularExpression shown(QStringLiteral("^(?:✓ )?(.+?)…? \\(((?:[A-Z][a-z]+\\+)+(?:[A-Z]|[^\\w\\s]|\\d)|[A-Z]|\\\\)\\)$"));
                const QRegularExpressionMatch match = shown.match(object->property(name).toString());
                if (match.hasMatch()) check(match.captured(1), match.captured(2));
            }
        }
        QVERIFY2(checked >= 45, qPrintable(QString::number(checked)));
    }

    void ratingKeysNeedAltAndLeaveDigitsAlone() {
        KeyWindow w;
        QVERIFY(w.window && w.ready);
        rawlab::WorkflowController& marks = *w.photo->workflow();
        for (const char* mode : {"editing", "selection"}) {
            w.reset();
            w.mode(mode);
            for (int stars = 5; stars >= 0; --stars) {
                QTest::keyClick(w.window, static_cast<Qt::Key>(Qt::Key_0 + stars), Qt::AltModifier);
                QCOMPARE(marks.currentPhotoRating(), stars);
            }
            for (int digit = 0; digit <= 5; ++digit) {
                QTest::keyClick(w.window, static_cast<Qt::Key>(Qt::Key_0 + digit));
                QTest::keyClick(w.window, static_cast<Qt::Key>(Qt::Key_0 + digit), Qt::ControlModifier);
                QCOMPARE(marks.currentPhotoRating(), 0);
            }
        }
        const QStringList colors = {QStringLiteral("red"), QStringLiteral("yellow"), QStringLiteral("green"), QStringLiteral("blue")};
        for (const Qt::KeyboardModifier held : {Qt::NoModifier, Qt::ShiftModifier}) {  // 法语键盘打数字要按住 Shift
            for (int i = 0; i < colors.size(); ++i) {
                QTest::keyClick(w.window, static_cast<Qt::Key>(Qt::Key_6 + i), held);
                QCOMPARE(marks.currentPhotoColorLabel(), colors.at(i));
            }
        }
        QTest::keyClick(w.window, Qt::Key_P, Qt::ShiftModifier);
        QCOMPARE(marks.currentPhotoPickFlag(), 0);
        for (const auto& [key, flag] : {std::pair{Qt::Key_P, 1}, std::pair{Qt::Key_X, -1}, std::pair{Qt::Key_U, 0}}) {
            QTest::keyClick(w.window, key);
            QCOMPARE(marks.currentPhotoPickFlag(), flag);
        }
    }

    void typingNeverTriggersShortcuts() {
        KeyWindow w;
        QVERIFY(w.window && w.ready);
        w.reset();
        // 编辑模式里没有一直显示的输入框，放一个进去，走的是同一条判断。
        QQmlComponent component(&w.engine);
        component.setData("import QtQuick\nTextInput { width: 300; activeFocusOnTab: true }", QUrl());
        const std::unique_ptr<QObject> created(component.create());
        auto* field = qobject_cast<QQuickItem*>(created.get());
        QVERIFY(field);
        field->setParentItem(w.window->findChild<QQuickItem*>(QStringLiteral("editorCanvasArea")));
        field->forceActiveFocus();
        const auto state = [&] {
            return QVariantList{w.mode(), w.photo->currentFolderIndex(), w.photo->fitMode(), w.photo->cropToolActive(), w.photo->localTools()->activeTool(),
                                w.photo->loupe()->splitCompareActive(), w.window->property("infoVisible"), w.window->property("libraryVisible"),
                                w.window->property("showInspectorDock"), w.window->property("modalOpen"), w.photo->workflow()->currentPhotoRating(),
                                w.photo->exposureEv(), w.photo->workflow()->currentPhotoPickFlag()};
        };
        w.photo->setExposureEv(1.0, false);
        const QVariantList before = state();
        const QString typed = QStringLiteral("gdfrkmqyzjsixpu0123456789+-=");
        for (const QChar c : typed) QTest::keyClick(w.window, c.toLatin1());
        QCOMPARE(field->property("text").toString(), typed);
        QCOMPARE(state(), before);
        QTest::keyClick(w.window, Qt::Key_Right);  // 光标已在末尾，输入框自己不用这个键
        for (const char* key : {"Ctrl+O", "Ctrl+Shift+E", "Ctrl+Shift+R", "Ctrl+Shift+C", "Ctrl+1", "Alt+5"}) send(w.window, QString::fromLatin1(key));
        QCOMPARE(state(), before);
        QTest::keyClick(w.window, Qt::Key_Tab);
        QCOMPARE(state(), before);
    }

    void escapeLeavesCompareDrawerAndPreview() {
        KeyWindow w;
        QVERIFY(w.window && w.ready);
        w.reset();
        send(w.window, QStringLiteral("Y"));
        QVERIFY(w.photo->loupe()->splitCompareActive());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QVERIFY(!w.photo->loupe()->splitCompareActive());

        w.window->resize(1100, 800);
        QTRY_VERIFY(w.window->property("compactLayout").toBool());
        send(w.window, QStringLiteral("Ctrl+Alt+L"));
        QVERIFY(w.window->property("libraryDrawerOpen").toBool());
        QTest::keyClick(w.window, Qt::Key_Escape);
        QVERIFY(!w.window->property("libraryDrawerOpen").toBool());

        send(w.window, QStringLiteral("F"));
        QCOMPARE(w.mode(), QStringLiteral("preview"));
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(w.mode(), QStringLiteral("editing"));
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.isEmpty() ? QString() : w.warnings.constFirst().toString()));
    }

    // 没有系统对话框时用的是 Qt 自带的，它和主窗口在同一个进程里，在里面打字不能动到后面的照片。
    void openDialogsBlockShortcuts() {
        KeyWindow w;
        QVERIFY(w.window && w.ready);
        auto* library = w.window->findChild<QObject*>(QStringLiteral("libraryDock"));
        const std::function<void()> dialogs[] = {
            [&] { send(w.window, QStringLiteral("Ctrl+O")); },
            [&] { send(w.window, QStringLiteral("Ctrl+Shift+O")); },
            [&] { QMetaObject::invokeMethod(library, "addFolderRequested"); },
        };
        const auto focused = [] { return qobject_cast<QQuickWindow*>(QGuiApplication::focusWindow()); };
        for (const auto& open : dialogs) {
            w.reset();
            w.photo->setExposureEv(1.0, false);
            open();
            QTRY_VERIFY(focused() && focused() != w.window);
            for (const char* key : {"Ctrl+Shift+R", "I", "R", "K", "G"}) send(focused(), QString::fromLatin1(key));
            QCOMPARE(w.photo->localTools()->layerCount(), 0);
            QVERIFY(!w.photo->cropToolActive());
            QVERIFY(!w.window->property("infoVisible").toBool());
            QCOMPARE(w.photo->exposureEv(), 1.0);
            QCOMPARE(w.mode(), QStringLiteral("editing"));
            QTest::keyClick(focused(), Qt::Key_Escape);
            QTRY_VERIFY(!w.window->property("modalOpen").toBool());
            w.window->requestActivate();  // offscreen 平台没有窗口管理器，不会自己把焦点交还
            QTRY_COMPARE(focused(), w.window);
            send(w.window, QStringLiteral("→"));
            QCOMPARE(w.photo->currentFolderIndex(), 2);
        }
    }

    // 反复按蒙版键只在第一次新建图层；箭头按筛选后的顺序走，裁切时不换照片。
    void maskKeysReuseLayersAndArrowsFollowTheFilter() {
        KeyWindow w;
        QVERIFY(w.window && w.ready);
        w.reset();
        rawlab::LocalToolsController& tools = *w.photo->localTools();
        for (const char* key : {"K", "M", "K", "K", "K", "Shift+M", "M"}) send(w.window, QString::fromLatin1(key));
        QCOMPARE(tools.layerCount(), 3);
        QVERIFY(tools.localMasksToolActive());
        QCOMPARE(tools.selectedComponent().value(QStringLiteral("kind")).toInt(), 0);
        send(w.window, QStringLiteral("M"));
        QVERIFY(!tools.localMasksToolActive());
        QCOMPARE(tools.layerCount(), 3);

        w.reset();
        w.photo->openFolderPhoto(0);
        QVERIFY(w.photo->workflow()->setRating(3));
        w.photo->openFolderPhoto(2);
        QVERIFY(w.photo->workflow()->setRating(3));
        w.photo->workflow()->setFilterMinRating(3);
        send(w.window, QStringLiteral("←"));
        QCOMPARE(w.photo->currentFolderIndex(), 0);
        send(w.window, QStringLiteral("←"));
        QCOMPARE(w.photo->currentFolderIndex(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(w.photo->settledEpoch() > 0u, 15000);
        send(w.window, QStringLiteral("R"));
        QVERIFY(w.photo->cropToolActive());
        send(w.window, QStringLiteral("→"));
        QCOMPARE(w.photo->currentFolderIndex(), 0);
        send(w.window, QStringLiteral("R"));
        send(w.window, QStringLiteral("→"));
        QCOMPARE(w.photo->currentFolderIndex(), 2);
    }

    void shortcutsWindowFitsInEveryLanguage_data() {
        QTest::addColumn<QString>("locale");
        for (const char* name : {"zh_CN", "en_US", "de_DE", "fr_FR", "ja_JP", "es_ES"}) QTest::newRow(name) << QString::fromLatin1(name);
    }
    // 设置 RAWLAB_MARKS_SCREENSHOT_DIR 时顺带保存截图供人工查看。
    void shortcutsWindowFitsInEveryLanguage() {
        QFETCH(QString, locale);
        KeyWindow w(locale);
        QVERIFY(w.window && w.ready);
        QObject* dialog = w.dialog("shortcutsDialog");
        send(w.window, QStringLiteral("?"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTest::qWait(300);
        const QString shots = qEnvironmentVariable("RAWLAB_MARKS_SCREENSHOT_DIR");
        const QImage image = w.window->grabWindow();
        if (!shots.isEmpty()) QVERIFY(image.save(QStringLiteral("%1/shortcuts-%2.png").arg(shots, locale.left(2))));
        auto* area = dialog->property("contentItem").value<QQuickItem*>();
        QList<QQuickItem*> pending = {area};
        int texts = 0;
        while (!pending.isEmpty()) {
            const QQuickItem* item = pending.takeLast();
            pending += item->childItems();
            const QString text = item->property("text").toString();
            if (text.isEmpty() || !item->property("truncated").isValid()) continue;
            ++texts;
            QVERIFY2(!item->property("truncated").toBool(), qPrintable(text));
            QVERIFY2(item->mapToItem(area, QPointF(0, item->height())).y() <= area->height(), qPrintable(text));  // 默认窗口下不用滚动
            if (!locale.startsWith(QLatin1String("zh")) && !locale.startsWith(QLatin1String("ja"))) QVERIFY2(!containsCjk(text), qPrintable(text));
        }
        QVERIFY(texts > 70);
    }

private:
    // 按键写法和快捷键窗口一致，例如 "Ctrl+Shift+Z"、"←"、"\\"。按下时就要生效，松开后不检查。
    static void send(QQuickWindow* window, const QString& text) {
        static const QHash<QString, QKeySequence> arrows = {{QStringLiteral("←"), Qt::Key_Left}, {QStringLiteral("→"), Qt::Key_Right}};
        const QKeySequence sequence = arrows.value(text, QKeySequence(text));
        QVERIFY2(sequence.count() == 1, qPrintable(text));
        QTest::keyPress(window, sequence[0].key(), sequence[0].keyboardModifiers());
        if (text != QLatin1String("\\")) QTest::keyRelease(window, sequence[0].key(), sequence[0].keyboardModifiers());
    }

    static std::function<QVariant()> prop(const QObject* object, const char* name) {
        return [object, name] { return object->property(name); };
    }

    static QHash<QString, KeyEffect> viewEffects(KeyWindow& w) {
        auto* loupe = w.photo->loupe();
        const auto mode = [&w] { return QVariant(w.mode()); };
        const auto index = [&w] { return QVariant(w.photo->currentFolderIndex()); };
        const auto actual = [&w] { w.photo->setActualSize(); };
        const auto zoom = [&w] { return QVariant(w.photo->fitMode() ? 0 : qRound(w.photo->zoomScale() * 100)); };
        return {
            {QStringLiteral("编辑"), {mode, QStringLiteral("editing"), [&w] { w.mode("selection"); }}},
            {QStringLiteral("选片"), {mode, QStringLiteral("selection")}},
            {QStringLiteral("纯预览"), {mode, QStringLiteral("preview")}},
            {QStringLiteral("上一张"), {index, 0}},
            {QStringLiteral("下一张"), {index, 2}},
            {QStringLiteral("分屏对比"), {[loupe] { return loupe->splitCompareActive(); }, true}},
            {QStringLiteral("按住查看调整前"), {[&w] { return w.photo->comparingBefore(); }, true, [&w] { w.photo->setComparingBefore(false); }}},
            {QStringLiteral("溢出警告"), {[loupe] { return loupe->clippingWarningsEnabled(); }, true}},
            {QStringLiteral("软打样"), {[loupe] { return loupe->softProofEnabled(); }, true}},
            {QStringLiteral("照片信息"), {prop(w.window, "infoVisible"), true}},
            {QStringLiteral("显示对焦点"), {[loupe] { return loupe->focusOverlayEnabled(); }, true}},
            {QStringLiteral("适合窗口"), {zoom, 0, actual}},
            {QStringLiteral("实际像素 · 100%"), {zoom, 100}},
            {QStringLiteral("放大"), {zoom, 125, actual}},
            {QStringLiteral("缩小"), {zoom, 80, actual}},
            {QStringLiteral("显示或收起两侧栏"), {[&w] { return w.window->property("libraryVisible").toBool() || w.window->property("showInspectorDock").toBool(); }, false}},
            {QStringLiteral("文件树"), {prop(w.window, "libraryVisible"), false}},
            {QStringLiteral("调整栏"), {prop(w.window, "showInspectorDock"), false}},
            {QStringLiteral("显示快捷键"), {prop(w.dialog("shortcutsDialog"), "opened"), true}},
        };
    }

    static QHash<QString, KeyEffect> editEffects(KeyWindow& w) {
        auto* tools = w.photo->localTools();
        const auto exposure = [&w] { return QVariant(w.photo->exposureEv()); };
        const auto brighten = [&w] { w.photo->setExposureEv(1.0, false); };
        const auto maskKind = [tools] { return QVariant(tools->localMasksToolActive() ? tools->selectedComponent().value(QStringLiteral("kind")).toInt() : -1); };
        // 文件对话框没有名字，按能选什么区分。
        const auto fileDialog = [&w](const char* selects, const char* title) {
            for (const QObject* object : w.window->findChildren<QObject*>()) {
                if (object->property(selects).isValid() && object->property("title").toString() == QString::fromUtf8(title)) return object;
            }
            return static_cast<const QObject*>(w.window);
        };
        const QObject* openFile = fileDialog("selectedFile", "打开照片");
        const QObject* openFolder = fileDialog("selectedFolder", "打开文件夹");
        const auto closeFiles = [openFile, openFolder] {
            for (const QObject* object : {openFile, openFolder}) QMetaObject::invokeMethod(const_cast<QObject*>(object), "close");
        };
        return {
            {QStringLiteral("撤销"), {exposure, 0.0, brighten}},
            {QStringLiteral("重做"), {exposure, 1.0, [&w, brighten] { brighten(); w.photo->undo(); }}},
            {QStringLiteral("自动调整"), {[&w] { return w.photo->undoActionText().contains(QStringLiteral("自动调整")); }, true, [&w] { QTRY_VERIFY_WITH_TIMEOUT(w.photo->autoAdjust()->canRun(), 10000); }}},
            {QStringLiteral("重置全部调整"), {[&w] { return w.photo->hasModifiedAdjustments(); }, false, [&w, brighten] { brighten(); w.photo->setContrast(0.4, false); }}},
            {QStringLiteral("裁切与几何"), {[&w] { return w.photo->cropToolActive(); }, true}},
            {QStringLiteral("笔刷蒙版"), {maskKind, 2}},
            {QStringLiteral("线性渐变"), {maskKind, 0}},
            {QStringLiteral("径向渐变"), {maskKind, 1}},
            {QStringLiteral("污点修复"), {[tools] { return tools->spotHealToolActive(); }, true}},
            {QStringLiteral("蒙版叠加显示"), {[tools] { return tools->showMaskOverlay(); }, false, [tools] { tools->setActiveTool(1); }}},
            {QStringLiteral("复制调整参数"), {prop(w.dialog("copyPasteScopeDialog"), "opened"), true}},
            {QStringLiteral("粘贴调整参数"), {exposure, 1.0, [&w, brighten] { brighten(); QVERIFY(w.photo->workflow()->copyCurrentAdjustments({})); w.photo->undo(); }}},
            {QStringLiteral("全选可见照片"), {[&w] { return w.photo->workflow()->selectedPhotoCount(); }, 3, [&w] { w.mode("selection"); }}},
            {QStringLiteral("打开照片"), {prop(openFile, "visible"), true, closeFiles}},
            {QStringLiteral("打开文件夹"), {prop(openFolder, "visible"), true, closeFiles}},
            {QStringLiteral("从相机导入"), {[&w] { return w.window->property("modalOpen"); }, true, closeFiles}},
            {QStringLiteral("导出照片"), {prop(w.dialog("exportDialog"), "opened"), true, [&w] { closeCamera(w); }}},
            {QStringLiteral("批量导出"), {prop(w.dialog("batchExportDialog"), "opened"), true}},
        };
    }
    static void closeCamera(const KeyWindow& w) {
        const QObject* layer = w.window->findChild<QObject*>(QStringLiteral("cameraLayer"));
        QVERIFY(layer);
        if (auto* camera = layer->findChild<QObject*>(QStringLiteral("cameraWorkspace"))) w.close(camera);
    }
};

QTEST_MAIN(WorkbenchShellTests)
#include "workbench_shell_tests.moc"
