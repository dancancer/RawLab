#include "../Bridge/DevelopController.h"
#include "../Generated/Strings.g.h"
#include "../Viewport/RawViewportItem.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QFile>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <array>
#include <string_view>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

QString fixturePath(const QString& name) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(name));
}

bool containsNonAsciiCjk(std::string_view text) {
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c >= 0xE3 && c <= 0xEF) {
            return true;
        }
    }
    return false;
}

}  // namespace

class WorkbenchShellTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    void localizationKeysHaveEnglishTranslations() {
        static constexpr std::array<std::string_view, 36> kCommonKeys = {{
            "编辑", "选片", "纯预览", "打开文件夹", "打开照片", "打开 RAW",
            "添加目录", "文件夹", "照片", "无照片", "文件树", "显示或收起文件树",
            "调整栏", "展开调整栏", "重置调整", "重置全部调整",
            "外观", "光线", "颜色", "效果", "细节", "几何",
            "曝光", "对比度", "高光", "阴影", "饱和度",
            "当前外观", "中性", "正在显影…",
            "GPU 自动", "仅 CPU", "强制 GPU",
            "照片信息", "更多", "关于 RawLab",
        }};
        for (const std::string_view key : kCommonKeys) {
            const std::string_view en =
                rawlab::generated::translate(key, rawlab::generated::Locale::En);
            QVERIFY2(!en.empty(), key.data());
            QVERIFY2(
                !containsNonAsciiCjk(en),
                qPrintable(QStringLiteral("Missing English translation in Strings.g.h for key: %1")
                               .arg(QString::fromUtf8(key.data(), static_cast<qsizetype>(key.size()))))
            );
        }
    }

    void directoryOpenAndParentAutoMount() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        const QString srcDng = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(QFile::exists(srcDng));
        const QString photoA = tempDir.filePath(QStringLiteral("01_alpha.dng"));
        const QString photoB = tempDir.filePath(QStringLiteral("02_beta.dng"));
        const QString ignoredTxt = tempDir.filePath(QStringLiteral("notes.txt"));
        QVERIFY(QFile::copy(srcDng, photoA));
        QVERIFY(QFile::copy(srcDng, photoB));
        {
            QFile f(ignoredTxt);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("ignore");
        }

        rawlab::DevelopController controller;
        controller.setPreviewLongEdge(256);

        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        controller.openFile(photoA);

        QCOMPARE(controller.currentFolderPath(), QDir(tempDir.path()).absolutePath());
        QCOMPARE(controller.folderPhotoNames(), QStringList({QStringLiteral("01_alpha.dng"), QStringLiteral("02_beta.dng")}));
        QCOMPARE(controller.currentFolderIndex(), 0);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));

        const quint64 epochA = controller.currentPhotoEpoch();
        frameSpy.clear();
        controller.openFolderPhoto(1);
        QCOMPARE(controller.currentFolderIndex(), 1);
        QCOMPARE(controller.fileName(), QStringLiteral("02_beta.dng"));
        QVERIFY(controller.currentPhotoEpoch() > epochA);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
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

        // Switch to Force GPU: either succeeds on GLES or fails cleanly with an explicit error,
        // and must always recover cleanly when switched back to CPU / Auto.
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

    void qmlWorkbenchTopologyAndResponsiveCollapse() {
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
        QVERIFY(menuBar != nullptr);
        QVERIFY(toolbar != nullptr);
        QVERIFY(statusBar != nullptr);
        QVERIFY(libraryDock != nullptr);
        QVERIFY(inspectorDock != nullptr);
        QCOMPARE(qRound(menuBar->height()), 28);
        QCOMPARE(qRound(toolbar->height()), 48);
        QCOMPARE(qRound(statusBar->height()), 40);
        QCOMPARE(qRound(libraryDock->width()), 232);
        QCOMPARE(window->property("compactLayout").toBool(), false);

        auto* controller = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(controller != nullptr);
        QCOMPARE(controller->lightGroupModified(), false);
        controller->setExposureEv(1.0, false);
        QCOMPARE(controller->lightGroupModified(), true);
        QCOMPARE(controller->hasModifiedAdjustments(), true);
        controller->resetAdjustments();
        QCOMPARE(controller->lightGroupModified(), false);

        // Verify compact breakpoint (< 1180 px): locks inspector to 280 px & switches library to overlay drawer.
        window->setWidth(1040);
        window->setHeight(740);
        QCoreApplication::processEvents();
        QCOMPARE(window->property("compactLayout").toBool(), true);
        QCOMPARE(qRound(window->property("effectiveInspectorWidth").toReal()), 280);
        QCOMPARE(window->property("showDockedLibrary").toBool(), false);
        QCOMPARE(window->property("showOverlayLibrary").toBool(), true);

        // Verify Editing -> Selection -> Preview transitions.
        QVERIFY(QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("selection"))));
        QCOMPARE(window->property("workspaceMode").toString(), QStringLiteral("selection"));
        QCOMPARE(window->property("inspectorVisible").toBool(), false);

        QVERIFY(QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("preview"))));
        QCOMPARE(window->property("workspaceMode").toString(), QStringLiteral("preview"));
        QCOMPARE(window->property("libraryVisible").toBool(), false);
        QCOMPARE(window->property("inspectorVisible").toBool(), false);

        QVERIFY(QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("editing"))));
        QCOMPARE(window->property("workspaceMode").toString(), QStringLiteral("editing"));
        QCOMPARE(window->property("inspectorVisible").toBool(), true);
    }
};

QTEST_MAIN(WorkbenchShellTests)
#include "workbench_shell_tests.moc"
