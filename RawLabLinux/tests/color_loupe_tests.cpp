#include <QtTest/QtTest>

#include "Bridge/DevelopController.h"
#include "Bridge/Loupe/ExifMetadataFormatter.h"
#include "Bridge/Loupe/LoupeController.h"
#include "Viewport/LinuxColorMonitor.h"
#include "Viewport/RawViewportItem.h"
#include "sony2fuji_c.h"

#include <QColor>
#include <QColorSpace>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QPainter>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QUrl>

#include <cmath>
#include <cstdlib>
#include <memory>
#include <mutex>

namespace {

QString fixturePath(const QString& rel) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/") + rel);
}

QString createTestPng(const QString& path, const QColor& fill, int w = 160, int h = 120) {
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(fill);
    img.save(path, "PNG");
    return path;
}

QString createHighContrastPng(const QString& path, int w = 160, int h = 120) {
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(QColor(128, 128, 128, 255));
    QPainter painter(&img);
    painter.fillRect(0, 0, w / 3, h, QColor(0, 0, 0, 255));
    painter.fillRect((2 * w) / 3, 0, w - (2 * w) / 3, h, QColor(255, 255, 255, 255));
    painter.end();
    img.save(path, "PNG");
    return path;
}

bool writeIccFile(const QString& path, QColorSpace::NamedColorSpace named) {
    const QByteArray bytes = QColorSpace(named).iccProfile();
    if (bytes.isEmpty()) return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(bytes) == bytes.size();
}

bool containsCjk(const QString& s) {
    static const QRegularExpression kCjk(QStringLiteral("[\\x{4E00}-\\x{9FFF}]"));
    return kCjk.match(s).hasMatch();
}

}  // namespace

class ColorLoupeTests : public QObject {
    Q_OBJECT

private slots:
    void testDisplayColorProfileAndSoftProof() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid());

        const QString p3Icc = dataDir.filePath(QStringLiteral("display_p3.icc"));
        const QString adobeIcc = dataDir.filePath(QStringLiteral("adobe_rgb.icc"));
        const QString badIcc = dataDir.filePath(QStringLiteral("corrupt.icc"));
        QVERIFY(writeIccFile(p3Icc, QColorSpace::DisplayP3));
        QVERIFY(writeIccFile(adobeIcc, QColorSpace::AdobeRgb));
        {
            QFile f(badIcc);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("NOT_AN_ICC_PROFILE_12345");
        }

        // Verify env-based Display ICC detection under AutoSystem
        qputenv("RAWLAB_DISPLAY_ICC_PROFILE", p3Icc.toUtf8());
        struct EnvGuard {
            ~EnvGuard() { qunsetenv("RAWLAB_DISPLAY_ICC_PROFILE"); }
        } envGuard;

        rawlab::LinuxColorMonitor monitor;
        monitor.setDataDir(dataDir.path());
        QCOMPARE(monitor.displayMode(), rawlab::DisplayProfileMode::AutoSystem);
        QCOMPARE(monitor.detectedSourceKind(), QStringLiteral("env"));
        QVERIFY(!monitor.detectedProfileName().isEmpty());

        const auto p3Pipeline = monitor.buildPipelineConfig();
        QCOMPARE(p3Pipeline.lutoolsExportColorSpace, static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_DISPLAY_P3));

        // Verify custom ICC rejection on corrupt file
        QString err;
        QVERIFY(!monitor.loadCustomDisplayIcc(badIcc, &err));
        QVERIFY(!err.isEmpty());
        QVERIFY(!monitor.loadCustomProofIcc(badIcc, &err));
        QVERIFY(!err.isEmpty());

        // Load valid custom display & proof ICCs and enable soft-proof
        QVERIFY(monitor.loadCustomDisplayIcc(p3Icc, &err));
        QCOMPARE(monitor.displayMode(), rawlab::DisplayProfileMode::CustomIcc);
        QVERIFY(monitor.loadCustomProofIcc(adobeIcc, &err));
        QCOMPARE(monitor.softProofGamut(), rawlab::SoftProofGamut::CustomIcc);
        monitor.setSoftProofEnabled(true);
        QVERIFY(monitor.softProofEnabled());

        // Verify color conversion produces measurable pixel shift when mapping sRGB primary red -> Display P3
        QImage satRed(4, 4, QImage::Format_RGBA8888);
        satRed.fill(QColor(255, 0, 0, 255));
        rawlab::DisplayColorPipelineConfig srgbToP3{};
        srgbToP3.renderedColorSpace = QColorSpace(QColorSpace::SRgb);
        srgbToP3.monitorColorSpace = QColorSpace(QColorSpace::DisplayP3);
        srgbToP3.needsMonitorTransform = true;
        const QImage mapped = srgbToP3.transformToDisplay(satRed);
        QVERIFY(!mapped.isNull());
        QCOMPARE(mapped.format(), QImage::Format_RGBA8888);
        const QColor mappedPx = mapped.pixelColor(2, 2);
        QVERIFY2(mappedPx.red() < 245 && mappedPx.green() > 30,
                 qPrintable(QStringLiteral("Expected sRGB->P3 primary shift, got rgb(%1,%2,%3)")
                                .arg(mappedPx.red()).arg(mappedPx.green()).arg(mappedPx.blue())));
        // Preview sRGB helper must produce the same display conversion for Preview-intent buffers
        const QImage previewMapped = srgbToP3.transformPreviewSrgbToDisplay(satRed);
        QCOMPARE(previewMapped.pixelColor(2, 2), mappedPx);

        // Verify setDataDir() to an empty directory resets in-memory preferences cleanly
        {
            QTemporaryDir emptyDataDir;
            QVERIFY(emptyDataDir.isValid());
            rawlab::LinuxColorMonitor resetMon;
            resetMon.setDataDir(dataDir.path());
            QCOMPARE(resetMon.displayMode(), rawlab::DisplayProfileMode::CustomIcc);
            resetMon.setDataDir(emptyDataDir.path());
            QCOMPARE(resetMon.displayMode(), rawlab::DisplayProfileMode::AutoSystem);
            QVERIFY(resetMon.customDisplayIccPath().isEmpty());
        }

        // Verify display_color.json persists display/proof prefs, but NOT softProofEnabled ON across restarts
        {
            rawlab::LinuxColorMonitor reloaded;
            reloaded.setDataDir(dataDir.path());
            QCOMPARE(reloaded.displayMode(), rawlab::DisplayProfileMode::CustomIcc);
            QCOMPARE(reloaded.customDisplayIccPath(), QDir::cleanPath(p3Icc));
            QCOMPARE(reloaded.softProofGamut(), rawlab::SoftProofGamut::CustomIcc);
            QCOMPARE(reloaded.customProofIccPath(), QDir::cleanPath(adobeIcc));
            QVERIFY(!reloaded.softProofEnabled());
        }

        // Verify preview wide-gamut & soft-proof rendering NEVER mutates user's adjustments or dirty state
        qunsetenv("RAWLAB_DISPLAY_ICC_PROFILE");
        const QString photoPath = createTestPng(photoDir.filePath(QStringLiteral("red.png")), QColor(220, 40, 30));
        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.loupe()->setDisplayProfileMode(static_cast<int>(rawlab::DisplayProfileMode::StandardSRgb));

        ctrl.openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        const quint64 ep1 = ctrl.settledEpoch();

        ctrl.loupe()->setDisplayProfileMode(static_cast<int>(rawlab::DisplayProfileMode::DisplayP3));
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > ep1, 15000);
        QVERIFY(!ctrl.hasModifiedAdjustments());

        const quint64 ep2 = ctrl.settledEpoch();
        ctrl.loupe()->setSoftProofGamut(static_cast<int>(rawlab::SoftProofGamut::AdobeRgb));
        ctrl.loupe()->setSoftProofEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > ep2, 15000);
        QVERIFY(!ctrl.hasModifiedAdjustments());
        QVERIFY(ctrl.loupe()->statusBarColorLabel().contains(QStringLiteral("Adobe RGB")));
        QVERIFY(ctrl.loupe()->softProofBannerText().contains(QStringLiteral("Adobe RGB")));
    }

    // 放大到 100% 时的局部画面必须和适合窗口时的画面同色，不论显示器配置和软打样怎么选。
    void detailTileHasTheColorsOfTheSettledFrame() {
        using namespace rawlab;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString photo = createTestPng(dir.filePath(QStringLiteral("red.png")), QColor(220, 40, 30));
        const QString adobeIcc = dir.filePath(QStringLiteral("adobe_rgb.icc"));
        QVERIFY(writeIccFile(adobeIcc, QColorSpace::AdobeRgb));

        std::mutex mutex;
        QImage settled;
        QImage tile;
        DevelopWorker worker(
            [&](std::shared_ptr<const RenderedFrame> frame) {
                std::lock_guard<std::mutex> lock(mutex);
                settled = frame->image;
            },
            [](uint64_t, uint64_t, const QString&) {}, {}, {},
            [&](std::shared_ptr<const DetailRoiFrame> roi) {
                std::lock_guard<std::mutex> lock(mutex);
                tile = roi->image;
            });

        struct Case { const char* name; DisplayProfileMode display; bool proof; SoftProofGamut gamut; };
        uint64_t epoch = 0u;
        for (const Case& c : {Case{"sRGB", DisplayProfileMode::StandardSRgb, false, SoftProofGamut::SRgb},
                              Case{"Display P3", DisplayProfileMode::DisplayP3, false, SoftProofGamut::SRgb},
                              Case{"custom ICC", DisplayProfileMode::CustomIcc, false, SoftProofGamut::SRgb},
                              Case{"Adobe RGB proof", DisplayProfileMode::StandardSRgb, true, SoftProofGamut::AdobeRgb}}) {
            LinuxColorMonitor monitor;
            QVERIFY(monitor.loadCustomDisplayIcc(adobeIcc));
            monitor.setDisplayMode(c.display);
            monitor.setSoftProofGamut(c.gamut);
            monitor.setSoftProofEnabled(c.proof);

            DevelopJob job{};
            job.photoEpoch = 1u;
            job.paramEpoch = ++epoch;
            job.photoPath = photo.toStdString();
            job.gpuMode = SONY2FUJI_GPU_OFF;
            job.previewLongEdge = 512u;
            job.params.rasterInput = true;
            job.colorPipeline = monitor.buildPipelineConfig();
            job.params.exportColorSpace = job.colorPipeline.lutoolsExportColorSpace;
            DevelopJob roi = job;
            roi.type = DevelopJob::Type::DetailRoi;
            roi.roiNormX0 = 0.25;
            roi.roiNormY0 = 0.25;
            roi.roiNormX1 = 0.75;
            roi.roiNormY1 = 0.75;
            roi.roiMaxLongEdge = 256u;

            settled = tile = QImage();
            worker.enqueueRender(job);
            QVERIFY(worker.waitForIdle(15000));
            worker.enqueueDetailRoi(roi);
            QVERIFY(worker.waitForIdle(15000));
            QVERIFY2(!settled.isNull() && !tile.isNull(), c.name);
            const QColor want = settled.pixelColor(settled.width() / 2, settled.height() / 2);
            const QColor got = tile.pixelColor(tile.width() / 2, tile.height() / 2);
            const QByteArray text = QStringLiteral("%1: tile %2, settled %3").arg(QLatin1String(c.name), got.name(), want.name()).toUtf8();
            QVERIFY2(std::abs(got.red() - want.red()) <= 3 && std::abs(got.green() - want.green()) <= 3 &&
                         std::abs(got.blue() - want.blue()) <= 3, text.constData());
        }
    }

    void testClippingWarningsAndAnalysis() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid());
        const QString photoPath = createHighContrastPng(photoDir.filePath(QStringLiteral("hc.png")));

        rawlab::DevelopController ctrl;
        rawlab::RawViewportItem viewport;
        ctrl.setDataDir(dataDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.attachViewport(&viewport);

        ctrl.openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        QVERIFY(ctrl.shadowClipped());
        QVERIFY(ctrl.highlightClipped());
        QVERIFY(ctrl.loupe()->shadowClipCount() > 0u);
        QVERIFY(ctrl.loupe()->highlightClipCount() > 0u);
        QVERIFY(!ctrl.loupe()->clippingWarningsEnabled());
        QVERIFY(!viewport.clippingOverlayVisible());

        // Turn clipping warnings ON -> triggers async ClippingAnalyze on worker and populates viewport mask
        ctrl.loupe()->toggleClippingWarnings();
        QVERIFY(ctrl.loupe()->clippingWarningsEnabled());
        QVERIFY(viewport.clippingOverlayVisible());
        QTRY_VERIFY_WITH_TIMEOUT(viewport.hasClippingMask(), 15000);

        // Subsequent settled edit computes clipping mask directly during render
        const quint64 prevEpoch = ctrl.settledEpoch();
        ctrl.setExposureEv(0.15, false);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > prevEpoch, 15000);
        const auto frame = viewport.submittedFrame();
        QVERIFY(frame != nullptr);
        QVERIFY(frame->hasClippingMask);
        QVERIFY(!frame->clippingMaskImage.isNull());

        // Sample shadow (left third) and highlight (right third) mask pixels
        const int midY = frame->clippingMaskImage.height() / 2;
        const QColor shadowPx = frame->clippingMaskImage.pixelColor(frame->clippingMaskImage.width() / 6, midY);
        const QColor midPx = frame->clippingMaskImage.pixelColor(frame->clippingMaskImage.width() / 2, midY);
        const QColor highPx = frame->clippingMaskImage.pixelColor((5 * frame->clippingMaskImage.width()) / 6, midY);
        QVERIFY2(shadowPx.alpha() > 0 && shadowPx.blue() > shadowPx.red(), "Expected blue shadow clipping mask");
        QCOMPARE(midPx.alpha(), 0);
        QVERIFY2(highPx.alpha() > 0 && highPx.red() > highPx.blue(), "Expected red highlight clipping mask");

        // Toggle OFF hides overlay
        ctrl.loupe()->toggleClippingWarnings();
        QVERIFY(!ctrl.loupe()->clippingWarningsEnabled());
        QVERIFY(!viewport.clippingOverlayVisible());

        // Regression: enabling Clipping AFTER Split-Compare is already active must NOT let Before clipping overwrite After clipping
        const quint64 ep2 = ctrl.settledEpoch();
        ctrl.setExposureEv(0.35, false);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > ep2, 15000);
        QVERIFY(!viewport.hasClippingMask());
        ctrl.loupe()->setSplitCompareActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.loupe()->splitBeforeFrame() != nullptr && viewport.hasCompareFrame(), 15000);
        ctrl.loupe()->setClippingWarningsEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(viewport.hasClippingMask(), 15000);
    }

    void testSplitViewCompareAndGeometryAlignment() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid());
        const QString photoPath = createTestPng(photoDir.filePath(QStringLiteral("mid.png")), QColor(90, 95, 100), 200, 140);

        rawlab::DevelopController ctrl;
        rawlab::RawViewportItem viewport;
        ctrl.setDataDir(dataDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.attachViewport(&viewport);

        ctrl.openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);

        // Apply exposure boost + non-trivial crop so geometry alignment is proved
        const quint64 ep1 = ctrl.settledEpoch();
        ctrl.setExposureEv(1.8, false);
        ctrl.setCropRect(0.10, 0.15, 0.70, 0.65, false);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > ep1, 15000);

        ctrl.loupe()->toggleSplitCompare();
        QVERIFY(ctrl.loupe()->splitCompareActive());
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.loupe()->splitBeforeFrame() != nullptr, 15000);
        QVERIFY(viewport.hasCompareFrame());
        QVERIFY(viewport.splitCompareActive());

        const auto afterFrame = viewport.submittedFrame();
        const auto beforeFrame = viewport.submittedCompareFrame();
        QVERIFY(afterFrame && beforeFrame);
        QCOMPARE(beforeFrame->image.size(), afterFrame->image.size());

        const QColor beforeCenter = beforeFrame->image.pixelColor(beforeFrame->image.width() / 2, beforeFrame->image.height() / 2);
        const QColor afterCenter = afterFrame->image.pixelColor(afterFrame->image.width() / 2, afterFrame->image.height() / 2);
        QVERIFY2(afterCenter.red() > beforeCenter.red() + 25,
                 qPrintable(QStringLiteral("Expected edited After (%1) brighter than neutral Before (%2)")
                                .arg(afterCenter.red()).arg(beforeCenter.red())));

        // Verify splitPosition clamping and reset
        ctrl.loupe()->setSplitPosition(0.01);
        QVERIFY(std::abs(ctrl.loupe()->splitPosition() - 0.05) < 1e-4);
        ctrl.loupe()->setSplitPosition(0.99);
        QVERIFY(std::abs(ctrl.loupe()->splitPosition() - 0.95) < 1e-4);
        QVERIFY(std::abs(viewport.splitPosition() - 0.95) < 1e-4);
        ctrl.loupe()->resetSplitPosition();
        QVERIFY(std::abs(ctrl.loupe()->splitPosition() - 0.5) < 1e-4);

        // Entering crop tool or pressing Escape exits split compare cleanly
        ctrl.setCropToolActive(true);
        QVERIFY(!ctrl.loupe()->splitCompareActive());
        QVERIFY(!viewport.splitCompareActive());

        ctrl.setCropToolActive(false);
        ctrl.loupe()->setSplitCompareActive(true);
        QVERIFY(ctrl.loupe()->splitCompareActive());
        QVERIFY(ctrl.loupe()->handleEscape());
        QVERIFY(!ctrl.loupe()->splitCompareActive());
        QVERIFY(!ctrl.loupe()->handleEscape());

        // Regression (Adversary 2 #1 & #2): cropping while Split-View is OFF & releasing interactive drag must invalidate splitBeforeFrame_
        QVERIFY(ctrl.loupe()->splitBeforeFrame() != nullptr);
        ctrl.setCropToolActive(true);
        ctrl.setCropRect(0.20, 0.20, 0.50, 0.50, true);
        ctrl.setCropRect(0.20, 0.20, 0.50, 0.50, false); // release with same final value
        ctrl.setCropToolActive(false);
        QVERIFY2(ctrl.loupe()->splitBeforeFrame() == nullptr, "Cached splitBeforeFrame_ must be invalidated after crop");

        // Regression (Adversary 2 #5 & Adversary 3 #2): activating Local Masks must exit Split-View
        ctrl.loupe()->setSplitCompareActive(true);
        QVERIFY(ctrl.loupe()->splitCompareActive());
        ctrl.localTools()->setActiveTool(1);
        QVERIFY(!ctrl.loupe()->splitCompareActive());
        ctrl.localTools()->deactivateTools();
    }

    void testExifMetadataAndFocusPointProjection() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid());

        // 1) Raster photo -> graceful EXIF fallback & NOT_RAW focus status
        const QString rasterPath = createTestPng(photoDir.filePath(QStringLiteral("sample.png")), QColor(110, 120, 130), 200, 100);
        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);

        ctrl.openFile(rasterPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        QCOMPARE(ctrl.loupe()->fileFormatBadge(), QStringLiteral("PNG"));
        QVERIFY(!ctrl.loupe()->fileSizeText().isEmpty());
        QVERIFY(ctrl.loupe()->dimensionsMpText().contains(QStringLiteral("200 × 100")));
        QVERIFY(!ctrl.loupe()->focusPointAvailable());
        QCOMPARE(ctrl.loupe()->focusStatusMessage(), ctrl.trKey(QStringLiteral("仅 RAW 照片支持对焦点显示")));

        // 2) Real JPEG fixture with EXIF metadata if present
        const QString jpegFixture = fixturePath(QStringLiteral("hdr/apple-legacy-macos26.jpg"));
        if (QFileInfo::exists(jpegFixture)) {
            const auto summary = rawlab::ExifMetadataFormatter::inspectPhoto(jpegFixture, true);
            QCOMPARE(summary.fileFormatBadge, QStringLiteral("JPEG"));
            QVERIFY(!summary.fileSizeText.isEmpty());
        }

        // 3) Real DNG fixture -> exercise RAW focus inspection & projection
        const QString dngFixture = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY2(QFileInfo::exists(dngFixture), qPrintable(dngFixture));
        ctrl.openFile(dngFixture);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        QCOMPARE(ctrl.loupe()->fileFormatBadge(), QStringLiteral("DNG"));
        ctrl.loupe()->toggleFocusOverlay();
        QVERIFY(ctrl.loupe()->focusOverlayEnabled());
        QVERIFY(!ctrl.loupe()->focusStatusMessage().isEmpty());

        // Exercise direct lutools focus projection C ABI across crop change
        sony2fuji_focus_point_info fakeAf{};
        fakeAf.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
        fakeAf.struct_size = sizeof(fakeAf);
        fakeAf.available = 1;
        fakeAf.status = SONY2FUJI_FOCUS_POINT_AVAILABLE;
        fakeAf.source = SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION;
        fakeAf.oriented_source_width = 6000;
        fakeAf.oriented_source_height = 4000;
        fakeAf.norm_x = 0.5;
        fakeAf.norm_y = 0.5;
        fakeAf.has_box = 1;
        fakeAf.norm_width = 0.1;
        fakeAf.norm_height = 0.1;

        rawlab::GeometryState cropped{};
        cropped.cropX = 0.2;
        cropped.cropY = 0.2;
        cropped.cropWidth = 0.6;
        cropped.cropHeight = 0.6;
        const sony2fuji_geometry_config gc = cropped.toFfiGeometryConfig();
        const sony2fuji_perspective_config pc = cropped.toFfiPerspectiveConfig();
        sony2fuji_focus_point_projection proj{};
        proj.version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
        proj.struct_size = sizeof(proj);
        QCOMPARE(sony2fuji_project_focus_point(&fakeAf, &gc, &pc, &proj), SONY2FUJI_STATUS_OK);
        QCOMPARE(proj.visible, 1);
        QVERIFY(std::abs(proj.norm_x - 0.5) < 0.02);
        QVERIFY(std::abs(proj.norm_y - 0.5) < 0.02);

        // Regression (Adversary 3 NB #3): ExifMetadataFormatter JSON edge cases
        const QByteArray edgeJson = R"({
            "Make": "SONY",
            "Model": "SONY ILCE-7CM2",
            "LensMake": "Sony",
            "LensModel": "FE 50mm F1.4 GM",
            "FocalLength": "50/1",
            "FocalLengthIn35mmFilm": 50,
            "FNumber": "14/10",
            "ExposureTime": "1/0",
            "PhotographicSensitivity": 400,
            "ExposureBiasValue": "-2/3",
            "DateTimeOriginal": "2025:06:02 11:58:37",
            "OffsetTimeOriginal": "+08:00"
        })";
        const auto edgeExif = rawlab::ExifMetadataFormatter::formatFromJson(
            QJsonDocument::fromJson(edgeJson).object(), QStringLiteral("/tmp/a.arw"), false, 12345678
        );
        QCOMPARE(edgeExif.cameraText, QStringLiteral("SONY ILCE-7CM2"));
        QCOMPARE(edgeExif.apertureText, QStringLiteral("f/1.4"));
        QVERIFY(edgeExif.shutterText.isEmpty());
        QCOMPARE(edgeExif.isoText, QStringLiteral("ISO 400"));
        QCOMPARE(edgeExif.exposureBiasText, QStringLiteral("-0.7 EV"));
    }

    void testQmlLoupeChromeShortcutsAndSixLocaleL10n() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid());
        const QString photoPath = createHighContrastPng(photoDir.filePath(QStringLiteral("ui.png")));

        QQmlApplicationEngine engine;
        QList<QQmlError> warnings;
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine,
                         [&warnings](const QList<QQmlError>& list) { warnings.append(list); });
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Failed to load RawLabLinux Main.qml");
        QVERIFY2(warnings.isEmpty(),
                 qPrintable(warnings.isEmpty() ? QString() : warnings.first().toString()));

        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        QVERIFY(window != nullptr);
        auto* ctrl = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(ctrl != nullptr);
        QVERIFY(ctrl->loupe() != nullptr);

        ctrl->setDataDir(dataDir.path());
        ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl->setPreviewLongEdge(320);
        ctrl->setAutoSaveTimerEnabled(false);

        // Verify all new P2-F QML chrome and overlay objectNames exist
        const QStringList expectedObjects = {
            QStringLiteral("splitCompareButton"),
            QStringLiteral("clippingButton"),
            QStringLiteral("focusPointButton"),
            QStringLiteral("statusColorProfilePill"),
            QStringLiteral("clippingWarningToggle"),
            QStringLiteral("histogramClippingSummary"),
            QStringLiteral("photoInfoOverlay"),
            QStringLiteral("splitCompareOverlay"),
            QStringLiteral("focusPointOverlay"),
            QStringLiteral("softProofBanner")
        };
        for (const QString& objName : expectedObjects) {
            QVERIFY2(window->findChild<QObject*>(objName) != nullptr,
                     qPrintable(QStringLiteral("Missing QML objectName: %1").arg(objName)));
        }
        QVERIFY(window->property("displayColorPopup").value<QObject*>() != nullptr);
        QVERIFY(window->property("shortcutsDialog").value<QObject*>() != nullptr);

        ctrl->openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u, 15000);

        // Toggle all loupe features cleanly
        ctrl->loupe()->toggleSplitCompare();
        ctrl->loupe()->toggleClippingWarnings();
        ctrl->loupe()->toggleFocusOverlay();
        ctrl->loupe()->toggleSoftProof();
        window->setProperty("infoVisible", true);
        QVERIFY(ctrl->loupe()->splitCompareActive());
        QVERIFY(ctrl->loupe()->clippingWarningsEnabled());
        QVERIFY(ctrl->loupe()->focusOverlayEnabled());
        QVERIFY(ctrl->loupe()->softProofEnabled());
        QVERIFY(window->property("infoVisible").toBool());

        // Regression: DisplayColorPopup softProofSwitch must visually reflect softProofEnabled == true
        QObject* popupObj = window->property("displayColorPopup").value<QObject*>();
        QVERIFY(popupObj != nullptr);
        QVERIFY(QMetaObject::invokeMethod(popupObj, "open"));
        QCoreApplication::processEvents();
        QObject* spSwitch = popupObj->findChild<QObject*>(QStringLiteral("softProofSwitch"));
        if (!spSwitch) {
            QObject* content = popupObj->property("contentItem").value<QObject*>();
            if (content) spSwitch = content->findChild<QObject*>(QStringLiteral("softProofSwitch"));
        }
        QVERIFY2(spSwitch != nullptr, "Missing softProofSwitch inside displayColorPopup");
        QVERIFY2(spSwitch->property("checked").toBool(), "softProofSwitch must reflect softProofEnabled == true");
        QVERIFY(QMetaObject::invokeMethod(popupObj, "close"));

        // Regression (Adversary 3 #1): toolbar right-zone row must never overflow its container at 1000px or 1180px
        auto* rightZone = window->findChild<QQuickItem*>(QStringLiteral("toolbarRightZone"));
        auto* rightRow = window->findChild<QQuickItem*>(QStringLiteral("toolbarRightRow"));
        QVERIFY(rightZone != nullptr && rightRow != nullptr);
        for (int w : {1000, 1180, 1440}) {
            window->setWidth(w);
            window->setHeight(920);
            QCoreApplication::processEvents();
            QVERIFY2(rightRow->width() <= rightZone->width() + 1.0,
                     qPrintable(QStringLiteral("Toolbar right row (%1px) overflowed zone (%2px) at window width %3px")
                                    .arg(rightRow->width()).arg(rightZone->width()).arg(w)));
        }
        window->setWidth(1440);
        window->setHeight(920);
        QVERIFY(ctrl->worker().waitForIdle(5000));

        // Verify 6-locale L10n coverage for all P2-F keys (including dynamic ShortcutsDialog & error strings)
        const QStringList p2fKeys = {
            QStringLiteral("显示色彩管理"), QStringLiteral("显示器色彩配置"), QStringLiteral("自动检测系统"),
            QStringLiteral("自定义 ICC"), QStringLiteral("自定义 ICC 文件"), QStringLiteral("系统已检测"),
            QStringLiteral("刷新系统配置"), QStringLiteral("软打样"), QStringLiteral("软打样预览"),
            QStringLiteral("目标色域"), QStringLiteral("加载 ICC 文件"), QStringLiteral("选择 ICC 配置文件"),
            QStringLiteral("退出软打样"), QStringLiteral("无法读取 ICC 配置文件"),
            QStringLiteral("ICC 配置文件无效或体积超限"),
            QStringLiteral("不支持的 ICC 配置文件（仅支持 RGB 配置文件）"),
            QStringLiteral("溢出警告"), QStringLiteral("阴影溢出"), QStringLiteral("高光溢出"),
            QStringLiteral("分屏对比"), QStringLiteral("调整前"), QStringLiteral("调整后"),
            QStringLiteral("双击重置居中"), QStringLiteral("相机"), QStringLiteral("镜头"),
            QStringLiteral("拍摄时间"), QStringLiteral("分辨率"), QStringLiteral("显示对焦点"),
            QStringLiteral("对焦点已位于裁切区域外"), QStringLiteral("对焦点不可用：手动对焦"),
            QStringLiteral("对焦点不可用：无对焦元数据"), QStringLiteral("对焦点不可用：暂不支持该机型的对焦点格式"),
            QStringLiteral("仅 RAW 照片支持对焦点显示"), QStringLiteral("对焦点不可用"),
            QStringLiteral("快捷键参考"), QStringLiteral("文件与导出"), QStringLiteral("视图与看图"),
            QStringLiteral("编辑与工具"), QStringLiteral("选片与筛选"), QStringLiteral("星级评分 (0-5)"),
            QStringLiteral("留用 / 淘汰 / 清除标记"), QStringLiteral("颜色标签 (红/黄/绿/蓝)"),
            QStringLiteral("全选可见照片"), QStringLiteral("蒙版叠加显示"), QStringLiteral("调整画笔大小 / 羽化"),
            QStringLiteral("显示快捷键"), QStringLiteral("按住查看调整前"),
            QStringLiteral("显示或收起两侧栏")
        };

        const QLocale locales[] = {
            QLocale(QLocale::Chinese, QLocale::SimplifiedChineseScript, QLocale::China),
            QLocale(QLocale::English, QLocale::UnitedStates),
            QLocale(QLocale::German, QLocale::Germany),
            QLocale(QLocale::French, QLocale::France),
            QLocale(QLocale::Japanese, QLocale::Japan),
            QLocale(QLocale::Spanish, QLocale::Spain)
        };
        for (int li = 0; li < 6; ++li) {
            QLocale::setDefault(locales[li]);
            for (const QString& key : p2fKeys) {
                const QString resolved = ctrl->trKey(key);
                QVERIFY2(!resolved.isEmpty(), qPrintable(QStringLiteral("Empty trKey for %1").arg(key)));
                if (li == 1 || li == 2 || li == 3 || li == 5) {
                    QVERIFY2(!containsCjk(resolved),
                             qPrintable(QStringLiteral("CJK leaked for key '%1' in locale %2: '%3'")
                                            .arg(key, locales[li].name(), resolved)));
                }
            }
        }
        QLocale::setDefault(locales[0]);
    }
};

QTEST_MAIN(ColorLoupeTests)
#include "color_loupe_tests.moc"
