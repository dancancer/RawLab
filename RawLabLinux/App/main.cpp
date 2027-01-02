#include "Bridge/DevelopController.h"
#include "Bridge/Store/SharedEditStore.h"
#include "Bridge/Updates/UpdateController.h"
#include "Generated/AdjustmentFieldSpec.g.h"
#include "Generated/AgentPolicy.g.h"
#include "Generated/Catalog.g.h"
#include "Generated/Strings.g.h"
#include "Generated/Version.g.h"
#include "PortalProbe.h"
#include "Viewport/RawViewportItem.h"
#include "Workspace/ThumbnailCache.h"
#include "sony2fuji_c.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <cstdlib>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

static_assert(rawlab::generated::kAllFields.size() == 120);
static_assert(rawlab::generated::kTransferFieldIds.size() == 117);
static_assert(rawlab::generated::kMasterRecipes.size() == 14);
static_assert(rawlab::generated::kBundledLooks.size() == 24);
static_assert(rawlab::generated::kBuildNumber >= 1);
static_assert(rawlab::generated::kNominalMaxPlanSteps >= 1);
static_assert(rawlab::generated::translate("曝光", rawlab::generated::Locale::En) == "Exposure");

namespace {

bool parseDoubleOption(const QCommandLineParser& parser, const QCommandLineOption& opt, double& outValue) {
    bool ok = false;
    const double parsed = parser.value(opt).toDouble(&ok);
    if (!ok || !std::isfinite(parsed)) {
        return false;
    }
    outValue = parsed;
    return true;
}

bool parseIntOption(const QCommandLineParser& parser, const QCommandLineOption& opt, int& outValue) {
    bool ok = false;
    const int parsed = parser.value(opt).toInt(&ok);
    if (!ok || parsed < 0) {
        return false;
    }
    outValue = parsed;
    return true;
}

void grabWindowOnNextSwap(QQuickWindow* window, const QString& path, bool waitThumbs) {
    auto doGrab = [window, path] {
        QObject::connect(
            window, &QQuickWindow::frameSwapped, window,
            [window, path] {
                const QImage frame = window->grabWindow();
                QCoreApplication::exit(!frame.isNull() && frame.save(path) ? 0 : 1);
            },
            static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::SingleShotConnection)
        );
        window->update();
    };
    if (waitThumbs) {
        QTimer::singleShot(150, window, [window, doGrab] {
            (void)rawlab::ThumbnailCache::shared().waitForIdle(15000);
            QCoreApplication::processEvents();
            QTimer::singleShot(120, window, doGrab);
        });
    } else {
        doGrab();
    }
}

void triggerSimulatedExternalConflict(rawlab::DevelopController* controller) {
    if (controller == nullptr || !controller->hasPhoto()) {
        return;
    }
    controller->setAutoSaveTimerEnabled(false);
    const double targetDraftEv = std::abs(controller->exposureEv() - 0.65) < 0.01 ? 0.85 : 0.65;
    controller->setExposureEv(targetDraftEv, false);

    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = controller->dataDir().toUtf8();
    if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK ||
        store == nullptr) {
        return;
    }
    QJsonObject settings;
    settings.insert(QStringLiteral("exposure"), -0.5);
    QJsonObject state;
    state.insert(QStringLiteral("settings"), settings);
    QJsonObject record;
    record.insert(QStringLiteral("state"), state);
    const QString canonical = rawlab::WorkspaceFolderModel::canonicalizePath(controller->currentPath());
    const QByteArray keyUtf8 = canonical.toUtf8();
    const QByteArray payload = QJsonDocument(record).toJson(QJsonDocument::Compact);
    (void)sony2fuji_edits_upsert(store, keyUtf8.constData(), payload.constData());
    sony2fuji_store_close(store);
    controller->checkExternalStoreNow();
}

void wireEmptySmokeCapture(QQuickWindow* window, const QString& path, bool waitThumbs) {
    QObject::connect(
        window, &QQuickWindow::frameSwapped, window,
        [window, path, waitThumbs] { grabWindowOnNextSwap(window, path, waitThumbs); },
        static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::SingleShotConnection)
    );
}

struct SmokeCaptureConfig {
    QString path;
    bool openProcessing = false;
    bool openExport = false;
    bool waitThumbs = false;
    bool simulateConflict = false;
    bool waitExternalReload = false;
};

void wirePhotoSmokeCapture(
    QQuickWindow* window,
    rawlab::DevelopController* controller,
    rawlab::RawViewportItem* viewport,
    const SmokeCaptureConfig& cfg
) {
    const quint64 targetPhotoEpoch = controller->currentPhotoEpoch();
    const quint64 targetParamEpoch = controller->currentParamEpoch();
    auto initialSettled = std::make_shared<bool>(false);
    auto initialParamEpoch = std::make_shared<quint64>(targetParamEpoch);
    auto captured = std::make_shared<bool>(false);

    QTimer::singleShot(60000, window, [captured] {
        if (!*captured) {
            std::fprintf(stderr, "Timed out waiting for settled photo frame in --smoke mode\n");
            std::fflush(stderr);
            QCoreApplication::exit(2);
        }
    });

    QObject::connect(controller, &rawlab::DevelopController::loadFailed, window,
                     [captured](const QString& message) {
                         if (!*captured) {
                             *captured = true;
                             std::fprintf(stderr, "Photo load failed: %s\n", qPrintable(message));
                             std::fflush(stderr);
                             QCoreApplication::exit(1);
                         }
                     });

    QObject::connect(
        viewport, &rawlab::RawViewportItem::frameUploaded, window,
        [window, controller, cfg, targetPhotoEpoch, targetParamEpoch, initialSettled, initialParamEpoch, captured](
            quint64 photoEpoch, quint64 paramEpoch, bool interactive
        ) {
            if (*captured || interactive || photoEpoch != targetPhotoEpoch || paramEpoch < targetParamEpoch) {
                return;
            }
            if (cfg.waitExternalReload) {
                if (!*initialSettled) {
                    *initialSettled = true;
                    *initialParamEpoch = paramEpoch;
                    std::printf("READY_FOR_EXTERNAL_EDIT\n");
                    std::fflush(stdout);
                    return;
                }
                if (paramEpoch <= *initialParamEpoch) {
                    return;
                }
            }
            *captured = true;
            if (cfg.simulateConflict) {
                triggerSimulatedExternalConflict(controller);
            }
            if (cfg.openProcessing) {
                if (QObject* inspector = window->property("inspectorDock").value<QObject*>()) {
                    (void)QMetaObject::invokeMethod(inspector, "openProcessingPopup");
                }
            }
            if (cfg.openExport) {
                if (QObject* dialog = window->property("exportDialog").value<QObject*>()) {
                    (void)QMetaObject::invokeMethod(dialog, "open");
                }
            }
            if (cfg.openProcessing || cfg.openExport || cfg.simulateConflict) {
                QTimer::singleShot(140, window, [window, cfg] {
                    grabWindowOnNextSwap(window, cfg.path, cfg.waitThumbs);
                });
            } else {
                grabWindowOnNextSwap(window, cfg.path, cfg.waitThumbs);
            }
        }
    );
}

struct StartupOptions {
    QString smokePath;
    QString openPath;
    QStringList addRoots;
    QString workspaceMode;
    QString inspectorTab;
    QString lookId;
    QString masterRecipeId;
    bool applyRecipeFromOriginal = false;
    double exposureEv = 0.0;
    bool hasExposure = false;
    int previewEdge = 2048;
    bool hasPreviewEdge = false;
    int windowWidth = 0;
    int windowHeight = 0;
    bool openDrawer = false;
    bool openProcessing = false;
    bool openExport = false;
    bool waitThumbs = false;
    bool simulateConflict = false;
    bool waitExternalReload = false;
};

int parseStartupOptions(const QGuiApplication& app, StartupOptions& out) {
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption smokeOpt(QStringLiteral("smoke"), QStringLiteral("Save rendered frame to <png> and exit."), QStringLiteral("png"));
    const QCommandLineOption openOpt(QStringLiteral("open"), QStringLiteral("Open <photo-or-folder> on startup."), QStringLiteral("path"));
    const QCommandLineOption addRootOpt(QStringLiteral("add-root"), QStringLiteral("Add a workspace root folder on startup."), QStringLiteral("dir"));
    const QCommandLineOption modeOpt(QStringLiteral("workspace-mode"), QStringLiteral("Initial mode: editing, selection, or preview."), QStringLiteral("mode"));
    const QCommandLineOption exposureOpt(QStringLiteral("exposure-ev"), QStringLiteral("Initial exposure adjustment in EV."), QStringLiteral("ev"));
    const QCommandLineOption previewEdgeOpt(QStringLiteral("preview-edge"), QStringLiteral("Preview long edge in pixels (0 = native)."), QStringLiteral("px"));
    const QCommandLineOption sizeOpt(QStringLiteral("window-size"), QStringLiteral("Override window size as WxH (>= 1000x680)."), QStringLiteral("WxH"));
    const QCommandLineOption openDrawerOpt(QStringLiteral("open-drawer"), QStringLiteral("Open compact library overlay drawer on startup."));
    const QCommandLineOption tabOpt(QStringLiteral("inspector-tab"), QStringLiteral("Initial inspector tab: looks, light, color, or detail."), QStringLiteral("tab"));
    const QCommandLineOption lookOpt(QStringLiteral("look"), QStringLiteral("Apply a bundled look id on startup."), QStringLiteral("id"));
    const QCommandLineOption recipeOpt(QStringLiteral("master-recipe"), QStringLiteral("Apply a master recipe id on startup."), QStringLiteral("id"));
    const QCommandLineOption fromOriginalOpt(QStringLiteral("apply-recipe-from-original"), QStringLiteral("Apply current recipe from original base after startup adjustments."));
    const QCommandLineOption openProcessingOpt(QStringLiteral("open-processing"), QStringLiteral("Open processing settings popup on startup."));
    const QCommandLineOption openExportOpt(QStringLiteral("open-export"), QStringLiteral("Open export dialog on startup."));
    const QCommandLineOption waitThumbsOpt(QStringLiteral("wait-thumbs"), QStringLiteral("Wait for background thumbnails before --smoke capture."));
    const QCommandLineOption conflictOpt(QStringLiteral("simulate-external-conflict"), QStringLiteral("Simulate an unsaved draft vs external edit conflict."));
    const QCommandLineOption extReloadOpt(QStringLiteral("smoke-after-external-reload"), QStringLiteral("Print READY_FOR_EXTERNAL_EDIT and capture after external reload."), QStringLiteral("png"));
    for (const auto& opt : {smokeOpt, openOpt, addRootOpt, modeOpt, exposureOpt, previewEdgeOpt, sizeOpt, openDrawerOpt,
                            tabOpt, lookOpt, recipeOpt, fromOriginalOpt, openProcessingOpt, openExportOpt, waitThumbsOpt, conflictOpt, extReloadOpt}) {
        parser.addOption(opt);
    }
    parser.addPositionalArgument(QStringLiteral("path"), QStringLiteral("Optional photo or folder path to open."));
    parser.process(app);

    out.hasExposure = parser.isSet(exposureOpt);
    if (out.hasExposure && !parseDoubleOption(parser, exposureOpt, out.exposureEv)) {
        std::fprintf(stderr, "Invalid --exposure-ev value\n");
        return 2;
    }
    out.hasPreviewEdge = parser.isSet(previewEdgeOpt);
    if (out.hasPreviewEdge && !parseIntOption(parser, previewEdgeOpt, out.previewEdge)) {
        std::fprintf(stderr, "Invalid --preview-edge value\n");
        return 2;
    }
    if (parser.isSet(sizeOpt)) {
        const QStringList dims = parser.value(sizeOpt).split(QLatin1Char('x'), Qt::SkipEmptyParts, Qt::CaseInsensitive);
        bool okW = false;
        bool okH = false;
        const int w = (dims.size() == 2) ? dims[0].toInt(&okW) : 0;
        const int h = (dims.size() == 2) ? dims[1].toInt(&okH) : 0;
        if (!okW || !okH || w < 1000 || h < 680) {
            std::fprintf(stderr, "Invalid --window-size value (expected WxH >= 1000x680)\n");
            return 2;
        }
        out.windowWidth = w;
        out.windowHeight = h;
    }
    if (parser.isSet(openOpt)) {
        out.openPath = parser.value(openOpt).trimmed();
        if (out.openPath.isEmpty()) {
            std::fprintf(stderr, "Empty --open path\n");
            return 1;
        }
    } else if (!parser.positionalArguments().isEmpty()) {
        out.openPath = parser.positionalArguments().constFirst().trimmed();
    }
    out.addRoots = parser.values(addRootOpt);
    out.workspaceMode = parser.isSet(modeOpt) ? parser.value(modeOpt).trimmed().toLower() : QString();
    if (!out.workspaceMode.isEmpty() &&
        out.workspaceMode != QStringLiteral("editing") &&
        out.workspaceMode != QStringLiteral("selection") &&
        out.workspaceMode != QStringLiteral("preview")) {
        std::fprintf(stderr, "Invalid --workspace-mode value (expected editing, selection, or preview)\n");
        return 2;
    }
    if (parser.isSet(extReloadOpt)) {
        out.smokePath = parser.value(extReloadOpt);
        out.waitExternalReload = true;
    } else if (parser.isSet(smokeOpt)) {
        out.smokePath = parser.value(smokeOpt);
    }
    out.inspectorTab = parser.isSet(tabOpt) ? parser.value(tabOpt).trimmed().toLower() : QString();
    out.lookId = parser.isSet(lookOpt) ? parser.value(lookOpt).trimmed() : QString();
    out.masterRecipeId = parser.isSet(recipeOpt) ? parser.value(recipeOpt).trimmed() : QString();
    out.applyRecipeFromOriginal = parser.isSet(fromOriginalOpt);
    out.openDrawer = parser.isSet(openDrawerOpt);
    out.openProcessing = parser.isSet(openProcessingOpt);
    out.openExport = parser.isSet(openExportOpt);
    out.waitThumbs = parser.isSet(waitThumbsOpt) || out.workspaceMode == QStringLiteral("selection");
    out.simulateConflict = parser.isSet(conflictOpt);
    return 0;
}

bool applyStartupOptions(QQuickWindow* window, const StartupOptions& opts) {
    if (opts.windowWidth > 0 && opts.windowHeight > 0) {
        window->setWidth(opts.windowWidth);
        window->setHeight(opts.windowHeight);
    }
    if (opts.openDrawer) {
        window->setProperty("libraryDrawerOpen", true);
    }
    if (opts.inspectorTab == QStringLiteral("looks") ||
        opts.inspectorTab == QStringLiteral("light") ||
        opts.inspectorTab == QStringLiteral("color") ||
        opts.inspectorTab == QStringLiteral("detail")) {
        if (QObject* inspector = window->property("inspectorDock").value<QObject*>()) {
            inspector->setProperty("activeGroup", opts.inspectorTab);
        }
    }

    auto* controller = window->property("controller").value<rawlab::DevelopController*>();
    auto* viewport = window->property("viewport").value<rawlab::RawViewportItem*>();
    if (controller != nullptr && opts.hasPreviewEdge) {
        controller->setPreviewLongEdge(opts.previewEdge);
    }
    if (controller != nullptr) {
        for (const QString& rootDir : opts.addRoots) {
            controller->addWorkspaceFolder(rootDir);
        }
    }
    if (!opts.openPath.isEmpty()) {
        if (controller == nullptr || viewport == nullptr) {
            std::fprintf(stderr, "Failed to resolve DevelopController or RawViewportItem from Main.qml\n");
            return false;
        }
        if (QFileInfo(opts.openPath).isDir()) {
            controller->openDirectory(opts.openPath);
        } else {
            controller->openFile(opts.openPath);
        }
        if (opts.hasExposure) {
            controller->setExposureEv(opts.exposureEv, false);
        }
        if (!opts.masterRecipeId.isEmpty()) {
            controller->applyMasterRecipe(opts.masterRecipeId);
            if (opts.applyRecipeFromOriginal) {
                controller->applyCurrentRecipeFromOriginal();
            }
        } else if (!opts.lookId.isEmpty()) {
            controller->applyBundledLook(opts.lookId);
        }
    } else if (controller != nullptr && opts.hasExposure) {
        controller->setExposureEv(opts.exposureEv, false);
    }

    if (opts.workspaceMode == QStringLiteral("selection") ||
        opts.workspaceMode == QStringLiteral("preview") ||
        opts.workspaceMode == QStringLiteral("editing")) {
        (void)QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, opts.workspaceMode));
    }

    const bool deferredSmokePopup = !opts.smokePath.isEmpty() && controller != nullptr && controller->hasPhoto();
    if (!deferredSmokePopup && opts.openProcessing) {
        if (QObject* inspector = window->property("inspectorDock").value<QObject*>()) {
            QTimer::singleShot(150, inspector, [inspector] {
                (void)QMetaObject::invokeMethod(inspector, "openProcessingPopup");
            });
        }
    }
    if (!deferredSmokePopup && opts.openExport) {
        if (QObject* dialog = window->property("exportDialog").value<QObject*>()) {
            QTimer::singleShot(150, dialog, [dialog] {
                (void)QMetaObject::invokeMethod(dialog, "open");
            });
        }
    }
    if (!opts.smokePath.isEmpty()) {
        if (controller != nullptr && viewport != nullptr && controller->hasPhoto() && opts.workspaceMode != QStringLiteral("selection")) {
            SmokeCaptureConfig cfg;
            cfg.path = opts.smokePath;
            cfg.openProcessing = opts.openProcessing;
            cfg.openExport = opts.openExport;
            cfg.waitThumbs = opts.waitThumbs;
            cfg.simulateConflict = opts.simulateConflict;
            cfg.waitExternalReload = opts.waitExternalReload;
            wirePhotoSmokeCapture(window, controller, viewport, cfg);
        } else {
            wireEmptySmokeCapture(window, opts.smokePath, opts.waitThumbs);
        }
    }
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    const QString disableXcbEgl = qEnvironmentVariable("RAWLAB_DISABLE_XCB_EGL").trimmed();
    const bool xcbEglDisabled = !disableXcbEgl.isEmpty() &&
                                disableXcbEgl != QStringLiteral("0") &&
                                disableXcbEgl.compare(QStringLiteral("false"), Qt::CaseInsensitive) != 0 &&
                                disableXcbEgl.compare(QStringLiteral("no"), Qt::CaseInsensitive) != 0;
    if (!qEnvironmentVariableIsSet("QT_XCB_GL_INTEGRATION") && !xcbEglDisabled) {
        qputenv("QT_XCB_GL_INTEGRATION", QByteArrayLiteral("xcb_egl"));
    }
    // ONNX Runtime 无法指定 WebGPU 用哪块显卡，核心在看到软件 Vulkan 驱动时会拒绝启用 AI 降噪。
    // 这里让 Vulkan 加载器忽略 lavapipe；必须早于任何线程和 Qt 对象，用户自己设过就不改。
    if (!qEnvironmentVariableIsSet("VK_LOADER_DRIVERS_DISABLE")) {
        qputenv("VK_LOADER_DRIVERS_DISABLE", QByteArrayLiteral("*lvp*"));
    }
    // 让“打开”和“导出”用系统自己的文件对话框；否则 Qt 会弹出它自带的简易版。
    bool usePortalTheme = !qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME");
    if (usePortalTheme && !rawlab::portalAnswersInTime()) {
        usePortalTheme = false;
        std::fprintf(stderr, "The desktop portal did not answer; using Qt's own file dialogs\n");
    }
    if (usePortalTheme) qputenv("QT_QPA_PLATFORMTHEME", QByteArrayLiteral("xdgdesktopportal"));
    int exitCode = 0;
    bool lookupMayBePending = false;
    QGuiApplication app(argc, argv);
    // 域名解析无法中途取消，Qt 销毁应用对象时会一直等它，断网时窗口关了进程还要留几十秒。
    // 走到这里时编辑已保存、界面已清理，直接结束进程。必须在第一次联网前连接，才能排在 Qt 的等待之前。
    QObject::connect(&app, &QObject::destroyed, [&] {
        if (lookupMayBePending) std::_Exit(exitCode);
    });
    if (usePortalTheme) qunsetenv("QT_QPA_PLATFORMTHEME"); // 不传给由本程序打开的浏览器
    QGuiApplication::setApplicationName(QStringLiteral("RawLab"));
    // Wayland 用它把窗口对应到桌面图标，须与 Packaging 里的 .desktop 文件同名。
    QGuiApplication::setDesktopFileName(QStringLiteral("io.raw_lab.RawLab"));
    QGuiApplication::setApplicationVersion(
        QString::fromUtf8(rawlab::generated::kVersion.data(),
                          static_cast<qsizetype>(rawlab::generated::kVersion.size())));
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/rawlab/io.raw_lab.RawLab.png")));
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [] {
        rawlab::ThumbnailCache::shared().clearAll();
        (void)rawlab::ThumbnailCache::shared().waitForIdle(2000);
        rawlab::SharedEditStore::releaseAll();
    });

    StartupOptions opts;
    if (const int parseRc = parseStartupOptions(app, opts); parseRc != 0) {
        return parseRc;
    }

    std::printf("libsony2fuji request ABI v%u, status OK=\"%s\"\n", SONY2FUJI_REQUEST_VERSION,
                sony2fuji_status_message(SONY2FUJI_STATUS_OK));
    std::fflush(stdout);

    QQmlApplicationEngine engine;
    engine.loadFromModule("RawLabLinux", "Main");
    if (engine.rootObjects().isEmpty()) {
        return 1;
    }

    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    if (window == nullptr || !applyStartupOptions(window, opts)) {
        return 1;
    }
    // 只在这里触发自动检查：加载主窗口的测试、--smoke 和打包后的自检都不能联网。
    auto* updates = window->property("updates").value<rawlab::UpdateController*>();
    if (updates && opts.smokePath.isEmpty()) updates->check(false);
    exitCode = QGuiApplication::exec();
    // 失败也算：总时限到了就报告失败，解析可能还在进行。
    using Status = rawlab::UpdateController::Status;
    lookupMayBePending = updates && (updates->status() == Status::Checking || updates->status() == Status::Failed);
    return exitCode;
}
