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
    const QString& path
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
        [window, path, targetPhotoEpoch, targetParamEpoch, captured](
            quint64 photoEpoch, quint64 paramEpoch, bool interactive
        ) {
            if (*captured || interactive || photoEpoch != targetPhotoEpoch || paramEpoch < targetParamEpoch) {
                return;
            }
            *captured = true;
            QObject::connect(
                window, &QQuickWindow::frameSwapped, window,
                [window, path] {
                    const QImage frame = window->grabWindow();
                    QCoreApplication::exit(!frame.isNull() && frame.save(path) ? 0 : 1);
                },
                static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::SingleShotConnection)
            );
            window->update();
        }
    );
}

}  // namespace

int main(int argc, char* argv[]) {
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("RawLab"));
    QGuiApplication::setApplicationVersion(
        QString::fromUtf8(rawlab::generated::kVersion.data(),
                          static_cast<qsizetype>(rawlab::generated::kVersion.size())));
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    QCommandLineParser parser;
    parser.addHelpOption();
    const QCommandLineOption smokeOpt(
        QStringLiteral("smoke"),
        QStringLiteral("Save the rendered frame to <png> and exit."),
        QStringLiteral("png")
    );
    const QCommandLineOption openOpt(
        QStringLiteral("open"),
        QStringLiteral("Open <photo-or-folder> on startup."),
        QStringLiteral("path")
    );
    const QCommandLineOption exposureOpt(
        QStringLiteral("exposure-ev"),
        QStringLiteral("Initial exposure adjustment in EV."),
        QStringLiteral("ev")
    );
    const QCommandLineOption previewEdgeOpt(
        QStringLiteral("preview-edge"),
        QStringLiteral("Preview long edge in pixels (default 2048; 0 = native)."),
        QStringLiteral("px")
    );
    const QCommandLineOption sizeOpt(
        QStringLiteral("window-size"),
        QStringLiteral("Override initial window size as WxH (minimum 1000x680, e.g. 1040x740)."),
        QStringLiteral("WxH")
    );
    const QCommandLineOption openDrawerOpt(
        QStringLiteral("open-drawer"),
        QStringLiteral("Open the compact library overlay drawer on startup when width < 1180.")
    );
    parser.addOption(smokeOpt);
    parser.addOption(openOpt);
    parser.addOption(exposureOpt);
    parser.addOption(previewEdgeOpt);
    parser.addOption(sizeOpt);
    parser.addOption(openDrawerOpt);
    parser.addPositionalArgument(QStringLiteral("path"), QStringLiteral("Optional photo or folder path to open."));
    parser.process(app);

    double initialExposure = 0.0;
    const bool hasExposure = parser.isSet(exposureOpt);
    if (hasExposure && !parseDoubleOption(parser, exposureOpt, initialExposure)) {
        std::fprintf(stderr, "Invalid --exposure-ev value\n");
        return 2;
    }

    int previewEdge = 2048;
    const bool hasPreviewEdge = parser.isSet(previewEdgeOpt);
    if (hasPreviewEdge && !parseIntOption(parser, previewEdgeOpt, previewEdge)) {
        std::fprintf(stderr, "Invalid --preview-edge value\n");
        return 2;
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
    if (window == nullptr) {
        return 1;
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
        window->setWidth(w);
        window->setHeight(h);
    }
    if (parser.isSet(openDrawerOpt)) {
        window->setProperty("libraryDrawerOpen", true);
    }

    auto* controller = window->property("controller").value<rawlab::DevelopController*>();
    auto* viewport = window->property("viewport").value<rawlab::RawViewportItem*>();

    if (controller != nullptr) {
        if (hasPreviewEdge) {
            controller->setPreviewLongEdge(previewEdge);
        }
        if (hasExposure) {
            controller->setExposureEv(initialExposure, false);
        }
    }

    QString openPath;
    if (parser.isSet(openOpt)) {
        openPath = parser.value(openOpt).trimmed();
        if (openPath.isEmpty()) {
            std::fprintf(stderr, "Empty --open path\n");
            return 1;
        }
    } else if (!parser.positionalArguments().isEmpty()) {
        openPath = parser.positionalArguments().constFirst().trimmed();
    }

    if (!openPath.isEmpty()) {
        if (controller == nullptr || viewport == nullptr) {
            std::fprintf(stderr, "Failed to resolve DevelopController or RawViewportItem from Main.qml\n");
            return 1;
        }
        if (QFileInfo(openPath).isDir()) {
            controller->openDirectory(openPath);
        } else {
            controller->openFile(openPath);
        }
    }

    if (parser.isSet(smokeOpt)) {
        if (controller != nullptr && controller->hasPhoto()) {
            wirePhotoSmokeCapture(window, controller, viewport, parser.value(smokeOpt));
        } else {
            wireEmptySmokeCapture(window, parser.value(smokeOpt));
        }
    }

    return QGuiApplication::exec();
}
