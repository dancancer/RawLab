#include "Bridge/DevelopController.h"
#include "Generated/AdjustmentFieldSpec.g.h"
#include "Generated/AgentPolicy.g.h"
#include "Generated/Catalog.g.h"
#include "Generated/Strings.g.h"
#include "Generated/Version.g.h"
#include "Viewport/RawViewportItem.h"
#include "sony2fuji_c.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>

#include <cmath>
#include <cstdio>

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

void wireEmptySmokeCapture(QQuickWindow* window, const QString& path) {
    // Queue grabWindow after frameSwapped to avoid re-entering the render loop.
    QObject::connect(
        window, &QQuickWindow::frameSwapped, window,
        [window, path] {
            const QImage frame = window->grabWindow();
            QCoreApplication::exit(!frame.isNull() && frame.save(path) ? 0 : 1);
        },
        static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::SingleShotConnection)
    );
}

void wirePhotoSmokeCapture(
    QQuickWindow* window,
    rawlab::DevelopController* controller,
    rawlab::RawViewportItem* viewport,
    const QString& path,
    bool openProcessing,
    bool openExport
) {
    const quint64 targetPhotoEpoch = controller->currentPhotoEpoch();
    const quint64 targetParamEpoch = controller->currentParamEpoch();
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
        [window, path, targetPhotoEpoch, targetParamEpoch, captured, openProcessing, openExport](
            quint64 photoEpoch, quint64 paramEpoch, bool interactive
        ) {
            if (*captured || interactive || photoEpoch != targetPhotoEpoch || paramEpoch < targetParamEpoch) {
                return;
            }
            *captured = true;
            auto grabOnNextSwap = [window, path] {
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
            if (openProcessing || openExport) {
                if (openProcessing) {
                    if (QObject* inspector = window->property("inspectorDock").value<QObject*>()) {
                        (void)QMetaObject::invokeMethod(inspector, "openProcessingPopup");
                    }
                }
                if (openExport) {
                    if (QObject* dialog = window->property("exportDialog").value<QObject*>()) {
                        (void)QMetaObject::invokeMethod(dialog, "open");
                    }
                }
                QTimer::singleShot(120, window, grabOnNextSwap);
            } else {
                grabOnNextSwap();
            }
        }
    );
}

struct StartupOptions {
    QString smokePath;
    QString openPath;
    QString inspectorTab;
    QString lookId;
    QString masterRecipeId;
    double exposureEv = 0.0;
    bool hasExposure = false;
    int previewEdge = 2048;
    bool hasPreviewEdge = false;
    int windowWidth = 0;
    int windowHeight = 0;
    bool openDrawer = false;
    bool openProcessing = false;
    bool openExport = false;
};

int parseStartupOptions(const QGuiApplication& app, StartupOptions& out) {
    QCommandLineParser parser;
    parser.addHelpOption();
    const QCommandLineOption smokeOpt(QStringLiteral("smoke"), QStringLiteral("Save the rendered frame to <png> and exit."), QStringLiteral("png"));
    const QCommandLineOption openOpt(QStringLiteral("open"), QStringLiteral("Open <photo-or-folder> on startup."), QStringLiteral("path"));
    const QCommandLineOption exposureOpt(QStringLiteral("exposure-ev"), QStringLiteral("Initial exposure adjustment in EV."), QStringLiteral("ev"));
    const QCommandLineOption previewEdgeOpt(QStringLiteral("preview-edge"), QStringLiteral("Preview long edge in pixels (default 2048; 0 = native)."), QStringLiteral("px"));
    const QCommandLineOption sizeOpt(QStringLiteral("window-size"), QStringLiteral("Override initial window size as WxH (minimum 1000x680, e.g. 1040x740)."), QStringLiteral("WxH"));
    const QCommandLineOption openDrawerOpt(QStringLiteral("open-drawer"), QStringLiteral("Open the compact library overlay drawer on startup when width < 1180."));
    const QCommandLineOption tabOpt(QStringLiteral("inspector-tab"), QStringLiteral("Initial inspector tab: looks, light, or color."), QStringLiteral("tab"));
    const QCommandLineOption lookOpt(QStringLiteral("look"), QStringLiteral("Apply a bundled look id on startup."), QStringLiteral("id"));
    const QCommandLineOption recipeOpt(QStringLiteral("master-recipe"), QStringLiteral("Apply a master recipe id on startup."), QStringLiteral("id"));
    const QCommandLineOption openProcessingOpt(QStringLiteral("open-processing"), QStringLiteral("Open the processing settings popup on startup."));
    const QCommandLineOption openExportOpt(QStringLiteral("open-export"), QStringLiteral("Open the export dialog on startup."));
    for (const auto& opt : {smokeOpt, openOpt, exposureOpt, previewEdgeOpt, sizeOpt, openDrawerOpt, tabOpt, lookOpt, recipeOpt, openProcessingOpt, openExportOpt}) {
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
    out.smokePath = parser.isSet(smokeOpt) ? parser.value(smokeOpt) : QString();
    out.inspectorTab = parser.isSet(tabOpt) ? parser.value(tabOpt).trimmed().toLower() : QString();
    out.lookId = parser.isSet(lookOpt) ? parser.value(lookOpt).trimmed() : QString();
    out.masterRecipeId = parser.isSet(recipeOpt) ? parser.value(recipeOpt).trimmed() : QString();
    out.openDrawer = parser.isSet(openDrawerOpt);
    out.openProcessing = parser.isSet(openProcessingOpt);
    out.openExport = parser.isSet(openExportOpt);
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
        opts.inspectorTab == QStringLiteral("color")) {
        if (QObject* inspector = window->property("inspectorDock").value<QObject*>()) {
            inspector->setProperty("activeGroup", opts.inspectorTab);
        }
    }

    auto* controller = window->property("controller").value<rawlab::DevelopController*>();
    auto* viewport = window->property("viewport").value<rawlab::RawViewportItem*>();
    if (controller != nullptr && opts.hasPreviewEdge) {
        controller->setPreviewLongEdge(opts.previewEdge);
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
        } else if (!opts.lookId.isEmpty()) {
            controller->applyBundledLook(opts.lookId);
        }
    } else if (controller != nullptr && opts.hasExposure) {
        controller->setExposureEv(opts.exposureEv, false);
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
        if (controller != nullptr && controller->hasPhoto()) {
            wirePhotoSmokeCapture(
                window, controller, viewport, opts.smokePath, opts.openProcessing, opts.openExport
            );
        } else {
            wireEmptySmokeCapture(window, opts.smokePath);
        }
    }
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("RawLab"));
    QGuiApplication::setApplicationVersion(
        QString::fromUtf8(rawlab::generated::kVersion.data(),
                          static_cast<qsizetype>(rawlab::generated::kVersion.size())));
    QQuickStyle::setStyle(QStringLiteral("Basic"));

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
    return QGuiApplication::exec();
}
