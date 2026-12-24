#include "../Bridge/DevelopController.h"
#include "../Generated/Strings.g.h"
#include "../Viewport/RawViewportItem.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>
#include <string_view>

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
};

QTEST_MAIN(WorkbenchShellTests)
#include "workbench_shell_tests.moc"
