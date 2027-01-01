#include "../Bridge/DevelopController.h"
#include "../Bridge/DevelopWorker.h"
#include "../Bridge/Rfb1Encoder.h"
#include "../Viewport/RawViewportItem.h"
#include "sony2fuji_c.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numeric>
#include <vector>

namespace {

QString fixturePath(const QString& name) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(name));
}

QString locateSony2FujiCli() {
    const QDir buildDir(QStringLiteral(RAWLAB_LUTOOLS_BUILD_DIR));
    const QString binCandidate = buildDir.filePath(QStringLiteral("bin/sony2fuji"));
    if (QFileInfo(binCandidate).isExecutable()) {
        return binCandidate;
    }
    const QString rootCandidate = buildDir.filePath(QStringLiteral("sony2fuji"));
    if (QFileInfo(rootCandidate).isExecutable()) {
        return rootCandidate;
    }
    return {};
}

struct PixelDiffMetrics {
    double meanAbsDiff = 0.0;
    int maxChannelDiff = 0;
    int width = 0;
    int height = 0;
};

PixelDiffMetrics compareImagesRgba8(const QImage& aIn, const QImage& bIn) {
    const QImage a = aIn.convertToFormat(QImage::Format_RGBA8888);
    const QImage b = bIn.convertToFormat(QImage::Format_RGBA8888);
    PixelDiffMetrics m{};
    m.width = a.width();
    m.height = a.height();

    double sumAbs = 0.0;
    const qint64 channelCount = static_cast<qint64>(a.width()) * a.height() * 3;
    for (int y = 0; y < a.height(); ++y) {
        const uchar* rowA = a.constScanLine(y);
        const uchar* rowB = b.constScanLine(y);
        for (int x = 0; x < a.width(); ++x) {
            for (int c = 0; c < 3; ++c) {
                const int d = std::abs(static_cast<int>(rowA[x * 4 + c]) - static_cast<int>(rowB[x * 4 + c]));
                sumAbs += static_cast<double>(d);
                m.maxChannelDiff = std::max(m.maxChannelDiff, d);
            }
        }
    }
    m.meanAbsDiff = channelCount > 0 ? (sumAbs / static_cast<double>(channelCount)) : 0.0;
    return m;
}

double averageLuma(const QImage& imgIn) {
    const QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
    double sum = 0.0;
    const qint64 pxCount = static_cast<qint64>(img.width()) * img.height();
    for (int y = 0; y < img.height(); ++y) {
        const uchar* row = img.constScanLine(y);
        for (int x = 0; x < img.width(); ++x) {
            sum += (static_cast<double>(row[x * 4 + 0]) +
                    static_cast<double>(row[x * 4 + 1]) +
                    static_cast<double>(row[x * 4 + 2])) /
                   3.0;
        }
    }
    return pxCount > 0 ? (sum / static_cast<double>(pxCount)) : 0.0;
}

bool waitForSettledUpload(
    rawlab::RawViewportItem& viewport,
    quint64 targetPhotoEpoch,
    quint64 targetParamEpoch,
    int timeoutMs = 30000
) {
    if (viewport.hasFrame() &&
        viewport.displayedPhotoEpoch() == targetPhotoEpoch &&
        viewport.displayedParamEpoch() >= targetParamEpoch) {
        return true;
    }
    QEventLoop loop;
    bool matched = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    auto conn = QObject::connect(
        &viewport, &rawlab::RawViewportItem::frameUploaded,
        [&](quint64 photoEpoch, quint64 paramEpoch, bool interactive) {
            if (!interactive && photoEpoch == targetPhotoEpoch && paramEpoch >= targetParamEpoch) {
                matched = true;
                loop.quit();
            }
        }
    );
    timer.start(timeoutMs);
    loop.exec();
    QObject::disconnect(conn);
    return matched;
}

bool waitForFrameSwap(QQuickWindow& window, int timeoutMs = 5000) {
    QEventLoop loop;
    bool swapped = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    auto conn = QObject::connect(
        &window, &QQuickWindow::frameSwapped,
        [&] {
            swapped = true;
            loop.quit();
        }
    );
    window.update();
    timer.start(timeoutMs);
    loop.exec();
    QObject::disconnect(conn);
    return swapped;
}

bool exportViaCli(
    const QString& cliPath,
    const QString& inputPath,
    bool isRaster,
    double exposureEv,
    const QString& outPngPath,
    QString& errOut
) {
    QTemporaryDir recipeDir;
    if (!recipeDir.isValid()) {
        errOut = QStringLiteral("Failed to create temp dir for CLI recipe");
        return false;
    }

    QJsonObject processing;
    processing[QStringLiteral("family")] = QStringLiteral("rawlab");
    processing[QStringLiteral("version")] = static_cast<int>(rawlab::kDefaultProcessingVersion);
    processing[QStringLiteral("quality")] = QStringLiteral("standard");

    QJsonObject input;
    input[QStringLiteral("path")] = inputPath;
    input[QStringLiteral("type")] = isRaster ? QStringLiteral("raster") : QStringLiteral("raw");

    QJsonObject exposure;
    exposure[QStringLiteral("mode")] = isRaster ? QStringLiteral("sensor") : QStringLiteral("preview");
    exposure[QStringLiteral("ev")] = exposureEv;

    QJsonObject edits;
    edits[QStringLiteral("exposure")] = exposure;

    QJsonObject output;
    output[QStringLiteral("path")] = outPngPath;
    output[QStringLiteral("format")] = QStringLiteral("png");
    output[QStringLiteral("color_space")] = QStringLiteral("srgb");

    QJsonObject root;
    root[QStringLiteral("schema_version")] = 24;
    root[QStringLiteral("processing")] = processing;
    root[QStringLiteral("input")] = input;
    root[QStringLiteral("edits")] = edits;
    root[QStringLiteral("output")] = output;

    const QString recipePath = recipeDir.filePath(QStringLiteral("recipe.json"));
    QFile file(recipePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        errOut = QStringLiteral("Failed to write CLI recipe JSON");
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    file.close();

    QProcess proc;
    proc.start(cliPath, {QStringLiteral("--recipe"), recipePath, QStringLiteral("--json")});
    if (!proc.waitForFinished(60000) || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        errOut = QStringLiteral("CLI exited with code %1: %2 %3")
                     .arg(proc.exitCode())
                     .arg(QString::fromUtf8(proc.readAllStandardOutput()),
                          QString::fromUtf8(proc.readAllStandardError()));
        return false;
    }
    return true;
}

double percentileMs(std::vector<double> samples, double p) {
    if (samples.empty()) {
        return 0.0;
    }
    std::sort(samples.begin(), samples.end());
    const size_t idx = std::min(
        samples.size() - 1,
        static_cast<size_t>(std::ceil(p * static_cast<double>(samples.size())) - 1.0)
    );
    return samples[idx];
}

}  // namespace

class DevelopViewportTests : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> testDataDir_;

private slots:
    void init() {
        testDataDir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(testDataDir_->isValid());
        qputenv("RAWLAB_DATA_DIR", testDataDir_->path().toUtf8());
    }

    void cleanupTestCase() {
        qunsetenv("RAWLAB_DATA_DIR");
        testDataDir_.reset();
    }

    void testRfb1EncodingAndIncrementalPatch();
    void testCooperativeCancellationAndLatestWins();
    void testStaleEpochRejection();
    void testPhotoSwitchClearsCaches();
    void testViewportMatchesCliWithin2Dn();
    void testFiftyRapidParameterUpdatesUiResponsiveness();
    void testHighlightsSignWbModePatchAndViewportZoom();
};

void DevelopViewportTests::testRfb1EncodingAndIncrementalPatch() {
    sony2fuji_session* session = nullptr;
    QCOMPARE(sony2fuji_session_create(&session), SONY2FUJI_STATUS_OK);
    QVERIFY(session != nullptr);

    rawlab::SessionCommitTracker tracker;
    rawlab::SdrDevelopParams base{};

    // First commit sends FullSnapshot.
    QCOMPARE(tracker.commit(session, base), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.fullSnapshotCount(), 1ull);
    QCOMPARE(tracker.incrementalPatchCount(), 0ull);
    QCOMPARE(tracker.skippedCommitCount(), 0ull);

    // Identical commit skips C ABI call cleanly.
    QCOMPARE(tracker.commit(session, base), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.skippedCommitCount(), 1ull);

    // Incremental patch encodes only the changed record with modeFlags == 1.
    rawlab::SdrDevelopParams next = base;
    next.exposureEv = 0.75f;
    uint32_t recCount = 0u;
    const std::vector<uint8_t> patchBytes = rawlab::encodeIncrementalPatch(base, next, &recCount);
    QCOMPARE(recCount, 1u);
    QVERIFY(patchBytes.size() == rawlab::kRfb1FrameHeaderBytes + rawlab::kRfb1RecordHeaderBytes + 4u);
    QCOMPARE(patchBytes[0], static_cast<uint8_t>('R'));
    QCOMPARE(patchBytes[1], static_cast<uint8_t>('F'));
    QCOMPARE(patchBytes[2], static_cast<uint8_t>('B'));
    QCOMPARE(patchBytes[3], static_cast<uint8_t>('1'));
    QCOMPARE(static_cast<uint16_t>(patchBytes[6] | (patchBytes[7] << 8u)), static_cast<uint16_t>(1u));

    QCOMPARE(tracker.commit(session, next), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.incrementalPatchCount(), 1ull);

    // Malformed frames must fail cleanly without corrupting session state.
    const std::vector<uint8_t> badMagic = {'B', 'A', 'D', '!', 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    QVERIFY(sony2fuji_apply_params_binary(session, badMagic.data(), badMagic.size()) != SONY2FUJI_STATUS_OK);

    const std::vector<uint8_t> truncated = {'R', 'F', 'B', '1', 1, 0};
    QVERIFY(sony2fuji_apply_params_binary(session, truncated.data(), truncated.size()) != SONY2FUJI_STATUS_OK);

    rawlab::Rfb1FrameBuilder unknownTag(rawlab::Rfb1FrameOp::IncrementalPatch);
    const uint32_t dummy = 1u;
    unknownTag.addRawRecord(0x0999u, static_cast<uint8_t>(rawlab::Rfb1ValueType::U32), 0u, &dummy, 4u);
    const std::vector<uint8_t> unknownFrame = unknownTag.build();
    QVERIFY(sony2fuji_apply_params_binary(session, unknownFrame.data(), unknownFrame.size()) != SONY2FUJI_STATUS_OK);

    rawlab::Rfb1FrameBuilder outOfRange(rawlab::Rfb1FrameOp::IncrementalPatch);
    outOfRange.addF32(rawlab::Rfb1Tag::ExposureEv, 999.0f);
    const std::vector<uint8_t> rangeFrame = outOfRange.build();
    QVERIFY(sony2fuji_apply_params_binary(session, rangeFrame.data(), rangeFrame.size()) != SONY2FUJI_STATUS_OK);

    // Session state must remain intact and accept a subsequent valid patch.
    rawlab::SdrDevelopParams afterErr = next;
    afterErr.contrast = 0.25f;
    QCOMPARE(tracker.commit(session, afterErr), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.incrementalPatchCount(), 2ull);

    QCOMPARE(sony2fuji_session_destroy(session), SONY2FUJI_STATUS_OK);
}

void DevelopViewportTests::testCooperativeCancellationAndLatestWins() {
    const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
    QVERIFY2(QFileInfo::exists(dngPath), qPrintable(dngPath));

    QQuickWindow window;
    window.setColor(QColor(0x1c, 0x1c, 0x1e));
    window.resize(256, 256);
    rawlab::RawViewportItem viewport(window.contentItem());
    viewport.setSize(QSizeF(256, 256));

    rawlab::DevelopController controller;
    controller.setCanvasMargin(0.0);
    controller.setPreviewLongEdge(256);
    controller.attachViewport(&viewport);

    window.show();
    controller.openFile(dngPath);
    QVERIFY(waitForSettledUpload(viewport, controller.currentPhotoEpoch(), controller.currentParamEpoch()));
    QVERIFY(waitForFrameSwap(window));
    const double neutralLuma = averageLuma(window.grabWindow());

    // Rapid interactive parameter burst ending at +1.5 EV.
    for (int i = 1; i <= 20; ++i) {
        const double ev = -0.5 + (2.0 * static_cast<double>(i) / 20.0);
        controller.setExposureEv(ev, true);
    }

    // Wait for debounce settle timer (120 ms) + final settled upload.
    QTRY_VERIFY_WITH_TIMEOUT(
        !controller.busy() &&
        controller.settledEpoch() == controller.currentParamEpoch() &&
        viewport.displayedParamEpoch() == controller.currentParamEpoch(),
        30000
    );
    QVERIFY(waitForFrameSwap(window));

    const uint64_t dropped = controller.worker().cancelledCount() + controller.worker().coalescedCount();
    std::printf(
        "[cancellation] burst=20 cancelled=%llu coalesced=%llu completed=%llu\n",
        static_cast<unsigned long long>(controller.worker().cancelledCount()),
        static_cast<unsigned long long>(controller.worker().coalescedCount()),
        static_cast<unsigned long long>(controller.worker().completedCount())
    );
    std::fflush(stdout);

    QVERIFY2(dropped > 0u, "Expected rapid burst to cancel or coalesce superseded jobs");
    QCOMPARE(controller.exposureEv(), 1.5);
    const double brightLuma = averageLuma(window.grabWindow());
    QVERIFY2(
        brightLuma > neutralLuma + 15.0,
        qPrintable(QStringLiteral("Expected +1.5 EV frame (luma=%1) to be brighter than 0 EV (luma=%2)")
                       .arg(brightLuma)
                       .arg(neutralLuma))
    );
}

void DevelopViewportTests::testStaleEpochRejection() {
    rawlab::RawViewportItem viewport;

    auto makeFrame = [](uint64_t photoEpoch, uint64_t paramEpoch, QColor color) {
        auto frame = std::make_shared<rawlab::RenderedFrame>();
        frame->image = QImage(32, 32, QImage::Format_RGBA8888);
        frame->image.fill(color);
        frame->photoEpoch = photoEpoch;
        frame->paramEpoch = paramEpoch;
        return frame;
    };

    QVERIFY(viewport.submitFrame(makeFrame(2u, 5u, Qt::white)));
    QCOMPARE(viewport.highestSubmittedPhotoEpoch(), 2ull);
    QCOMPARE(viewport.highestSubmittedParamEpoch(), 5ull);

    // Older paramEpoch on same photo must be rejected.
    QVERIFY(!viewport.submitFrame(makeFrame(2u, 4u, Qt::red)));
    // Older photoEpoch with higher paramEpoch must also be rejected.
    QVERIFY(!viewport.submitFrame(makeFrame(1u, 99u, Qt::blue)));
    QCOMPARE(viewport.highestSubmittedPhotoEpoch(), 2ull);
    QCOMPARE(viewport.highestSubmittedParamEpoch(), 5ull);

    // Newer paramEpoch on same photo is accepted.
    QVERIFY(viewport.submitFrame(makeFrame(2u, 6u, Qt::green)));
    QCOMPARE(viewport.highestSubmittedParamEpoch(), 6ull);

    // Clearing for photoEpoch 3 rejects any frame from photoEpoch <= 2.
    viewport.clearFrame(3u);
    QVERIFY(!viewport.hasFrame());
    QVERIFY(!viewport.submitFrame(makeFrame(2u, 100u, Qt::yellow)));
    QVERIFY(viewport.submitFrame(makeFrame(3u, 1u, Qt::cyan)));
    QCOMPARE(viewport.highestSubmittedPhotoEpoch(), 3ull);
    QCOMPARE(viewport.highestSubmittedParamEpoch(), 1ull);
}

void DevelopViewportTests::testPhotoSwitchClearsCaches() {
    const QString rasterPath = fixturePath(QStringLiteral("golden-raster.png"));
    const QString rawPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
    QVERIFY(QFileInfo::exists(rasterPath));
    QVERIFY(QFileInfo::exists(rawPath));

    QQuickWindow window;
    window.resize(256, 256);
    rawlab::RawViewportItem viewport(window.contentItem());
    viewport.setSize(QSizeF(256, 256));

    rawlab::DevelopController controller;
    controller.setCanvasMargin(0.0);
    controller.setPreviewLongEdge(256);
    controller.attachViewport(&viewport);

    window.show();
    controller.openFile(rasterPath);
    QVERIFY(waitForSettledUpload(viewport, controller.currentPhotoEpoch(), controller.currentParamEpoch()));
    QVERIFY2(controller.worker().cachedRasterBytes() > 0u, "Raster open must populate cachedRaster_");
    QVERIFY(viewport.hasFrame());

    // Switch to RAW photo: cached raster must drop to 0 bytes.
    controller.openFile(rawPath);
    QVERIFY(waitForSettledUpload(viewport, controller.currentPhotoEpoch(), controller.currentParamEpoch()));
    QCOMPARE(controller.worker().cachedRasterBytes(), static_cast<size_t>(0u));
    QVERIFY(viewport.hasFrame());

    // Clear photo: cached raster stays 0 and viewport frame is cleared.
    controller.clearPhoto();
    QVERIFY(controller.worker().waitForIdle(10000));
    QCOMPARE(controller.worker().cachedRasterBytes(), static_cast<size_t>(0u));
    QVERIFY(!viewport.hasFrame());
    QVERIFY(!controller.hasPhoto());
}

void DevelopViewportTests::testViewportMatchesCliWithin2Dn() {
    const QString cliPath = locateSony2FujiCli();
    QVERIFY2(!cliPath.isEmpty(), "Could not locate sony2fuji CLI binary in RAWLAB_LUTOOLS_BUILD_DIR");

    struct ParityCase {
        const char* label;
        const char* fixtureName;
        bool isRaster;
        double exposureEv;
    };

    const ParityCase cases[] = {
        {"RAW bayer-demosaic.dng (+0.75 EV)", "bayer-demosaic.dng", false, 0.75},
        {"Raster golden-raster.png (+0.50 EV)", "golden-raster.png", true, 0.50}
    };

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    for (const ParityCase& tc : cases) {
        const QString srcPath = fixturePath(QString::fromLatin1(tc.fixtureName));
        QVERIFY2(QFileInfo::exists(srcPath), qPrintable(srcPath));

        const QString refPngPath = tempDir.filePath(QStringLiteral("cli_%1.png").arg(QString::fromLatin1(tc.fixtureName)));
        QString cliErr;
        QVERIFY2(exportViaCli(cliPath, srcPath, tc.isRaster, tc.exposureEv, refPngPath, cliErr), qPrintable(cliErr));

        const QImage refImg(refPngPath);
        QVERIFY2(!refImg.isNull(), qPrintable(refPngPath));

        QQuickWindow window;
        window.setColor(QColor(0x1c, 0x1c, 0x1e));
        window.resize(refImg.width(), refImg.height());
        rawlab::RawViewportItem viewport(window.contentItem());
        viewport.setSize(QSizeF(refImg.width(), refImg.height()));

        rawlab::DevelopController controller;
        controller.setCanvasMargin(0.0);
        controller.setPreviewLongEdge(0);  // Native resolution FINAL render
        controller.setExposureEv(tc.exposureEv, false);
        controller.attachViewport(&viewport);

        window.show();
        controller.openFile(srcPath);
        QVERIFY2(
            waitForSettledUpload(viewport, controller.currentPhotoEpoch(), controller.currentParamEpoch(), 30000),
            tc.label
        );
        QVERIFY(waitForFrameSwap(window));

        const QImage grabbed = window.grabWindow();
        QCOMPARE(grabbed.size(), refImg.size());

        const PixelDiffMetrics diff = compareImagesRgba8(grabbed, refImg);
        std::printf(
            "[parity] %s (%dx%d): meanAbsDiff=%.4f DN, maxChannelDiff=%d DN\n",
            tc.label, diff.width, diff.height, diff.meanAbsDiff, diff.maxChannelDiff
        );
        std::fflush(stdout);

        QVERIFY2(
            diff.meanAbsDiff <= 0.5,
            qPrintable(QStringLiteral("%1 meanAbsDiff=%2 > 0.5 DN").arg(QString::fromLatin1(tc.label)).arg(diff.meanAbsDiff))
        );
        QVERIFY2(
            diff.maxChannelDiff <= 2,
            qPrintable(QStringLiteral("%1 maxChannelDiff=%2 > 2 DN").arg(QString::fromLatin1(tc.label)).arg(diff.maxChannelDiff))
        );
    }
}

void DevelopViewportTests::testFiftyRapidParameterUpdatesUiResponsiveness() {
    const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
    QVERIFY(QFileInfo::exists(dngPath));

    constexpr int kSteps = 50;

    // 1. Baseline: empty QQuickWindow event-loop turn latency across 50 ticks.
    std::vector<double> baselineTurnsMs;
    baselineTurnsMs.reserve(kSteps);
    {
        QQuickWindow baselineWindow;
        baselineWindow.resize(320, 240);
        baselineWindow.show();
        QVERIFY(waitForFrameSwap(baselineWindow));

        QEventLoop loop;
        QElapsedTimer turnTimer;
        int tick = 0;
        QTimer ticker;
        ticker.setInterval(1);
        QObject::connect(&ticker, &QTimer::timeout, [&] {
            if (tick > 0) {
                baselineTurnsMs.push_back(static_cast<double>(turnTimer.nsecsElapsed()) / 1e6);
            }
            turnTimer.restart();
            if (++tick > kSteps) {
                ticker.stop();
                loop.quit();
            }
        });
        turnTimer.start();
        ticker.start();
        loop.exec();
    }

    // 2. Active: 50 consecutive RFB1 incremental patches while DevelopWorker renders bayer-demosaic.dng.
    std::vector<double> uiCallMs;
    std::vector<double> activeTurnsMs;
    uiCallMs.reserve(kSteps);
    activeTurnsMs.reserve(kSteps);

    QQuickWindow window;
    window.resize(320, 240);
    rawlab::RawViewportItem viewport(window.contentItem());
    viewport.setSize(QSizeF(320, 240));

    rawlab::DevelopController controller;
    controller.setCanvasMargin(0.0);
    controller.setPreviewLongEdge(512);
    controller.attachViewport(&viewport);

    window.show();
    controller.openFile(dngPath);
    QVERIFY(waitForSettledUpload(viewport, controller.currentPhotoEpoch(), controller.currentParamEpoch()));

    {
        QEventLoop loop;
        QElapsedTimer turnTimer;
        int tick = 0;
        QTimer ticker;
        ticker.setInterval(1);
        QObject::connect(&ticker, &QTimer::timeout, [&] {
            if (tick > 0) {
                activeTurnsMs.push_back(static_cast<double>(turnTimer.nsecsElapsed()) / 1e6);
            }
            turnTimer.restart();
            if (tick < kSteps) {
                const double ev = -1.0 + (2.0 * static_cast<double>(tick + 1) / static_cast<double>(kSteps));
                QElapsedTimer callTimer;
                callTimer.start();
                controller.setExposureEv(ev, true);
                uiCallMs.push_back(static_cast<double>(callTimer.nsecsElapsed()) / 1e6);
                ++tick;
            } else {
                ticker.stop();
                loop.quit();
            }
        });
        turnTimer.start();
        ticker.start();
        loop.exec();
    }

    QTRY_VERIFY_WITH_TIMEOUT(
        !controller.busy() &&
        controller.settledEpoch() == controller.currentParamEpoch() &&
        viewport.displayedParamEpoch() == controller.currentParamEpoch(),
        30000
    );

    const double baseMax = *std::max_element(baselineTurnsMs.begin(), baselineTurnsMs.end());
    const double baseP99 = percentileMs(baselineTurnsMs, 0.99);
    const double callMax = *std::max_element(uiCallMs.begin(), uiCallMs.end());
    const double callP99 = percentileMs(uiCallMs, 0.99);
    const double activeMax = *std::max_element(activeTurnsMs.begin(), activeTurnsMs.end());
    const double activeP99 = percentileMs(activeTurnsMs, 0.99);

    std::printf(
        "[ui-latency] baseline(50x) max=%.3f ms p99=%.3f ms | "
        "active(50x RFB1) uiCall max=%.3f ms p99=%.3f ms, "
        "eventLoopTurn max=%.3f ms p99=%.3f ms "
        "(patches=%llu cancelled=%llu coalesced=%llu)\n",
        baseMax, baseP99,
        callMax, callP99,
        activeMax, activeP99,
        static_cast<unsigned long long>(controller.worker().incrementalPatchCount()),
        static_cast<unsigned long long>(controller.worker().cancelledCount()),
        static_cast<unsigned long long>(controller.worker().coalescedCount())
    );
    std::fflush(stdout);

    QVERIFY2(callMax < 5.0, qPrintable(QStringLiteral("maxUiCallMs=%1 >= 5.0 ms").arg(callMax)));
    QVERIFY2(activeMax < 25.0, qPrintable(QStringLiteral("maxEventLoopTurnMs=%1 >= 25.0 ms").arg(activeMax)));
}

void DevelopViewportTests::testHighlightsSignWbModePatchAndViewportZoom() {
    // 1. Highlights wire sign inversion: UI -0.5 -> wire +0.5; rendering -0.8 is darker in highlights than +0.8.
    rawlab::SdrDevelopParams neutral{};
    rawlab::SdrDevelopParams recover = neutral;
    recover.highlights = -0.5f;
    uint32_t hlRecCount = 0u;
    const std::vector<uint8_t> hlPatch = rawlab::encodeIncrementalPatch(neutral, recover, &hlRecCount);
    QCOMPARE(hlRecCount, 1u);
    QCOMPARE(hlPatch.size(), rawlab::kRfb1FrameHeaderBytes + rawlab::kRfb1RecordHeaderBytes + 4u);
    const uint16_t hlTag = static_cast<uint16_t>(
        hlPatch[rawlab::kRfb1FrameHeaderBytes] | (hlPatch[rawlab::kRfb1FrameHeaderBytes + 1u] << 8u)
    );
    QCOMPARE(hlTag, static_cast<uint16_t>(rawlab::Rfb1Tag::Highlights));
    float wireHl = 0.0f;
    std::memcpy(&wireHl, hlPatch.data() + rawlab::kRfb1FrameHeaderBytes + rawlab::kRfb1RecordHeaderBytes, sizeof(wireHl));
    QCOMPARE(wireHl, 0.5f);

    const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
    QVERIFY(QFileInfo::exists(dngPath));

    QQuickWindow win;
    win.setColor(QColor(0x1c, 0x1c, 0x1e));
    win.resize(128, 96);
    rawlab::RawViewportItem viewport(win.contentItem());
    viewport.setSize(QSizeF(128, 96));

    rawlab::DevelopController controller;
    controller.setCanvasMargin(0.0);
    controller.setPreviewLongEdge(0);
    controller.setExposureEv(1.0, false);
    controller.setHighlights(-0.8, false);
    controller.attachViewport(&viewport);

    win.show();
    controller.openFile(dngPath);
    QVERIFY(waitForSettledUpload(viewport, controller.currentPhotoEpoch(), controller.currentParamEpoch()));
    QVERIFY(waitForFrameSwap(win));
    const QImage recoveredImg = win.grabWindow();

    controller.setHighlights(0.8, false);
    QVERIFY(waitForSettledUpload(viewport, controller.currentPhotoEpoch(), controller.currentParamEpoch()));
    QVERIFY(waitForFrameSwap(win));
    const QImage liftedImg = win.grabWindow();

    auto topQuartileLuma = [](const QImage& imgIn) {
        const QImage img = imgIn.convertToFormat(QImage::Format_RGBA8888);
        std::vector<double> lumas;
        lumas.reserve(static_cast<size_t>(img.width() * img.height()));
        for (int y = 0; y < img.height(); ++y) {
            const uchar* row = img.constScanLine(y);
            for (int x = 0; x < img.width(); ++x) {
                lumas.push_back((row[x * 4 + 0] + row[x * 4 + 1] + row[x * 4 + 2]) / 3.0);
            }
        }
        std::sort(lumas.begin(), lumas.end());
        const size_t start = (lumas.size() * 3u) / 4u;
        double sum = 0.0;
        for (size_t i = start; i < lumas.size(); ++i) sum += lumas[i];
        return sum / static_cast<double>(lumas.size() - start);
    };
    const double recoveredBright = topQuartileLuma(recoveredImg);
    const double liftedBright = topQuartileLuma(liftedImg);
    std::printf("[highlights-sign] top25%% luma: ui=-0.8 -> %.2f, ui=+0.8 -> %.2f\n", recoveredBright, liftedBright);
    std::fflush(stdout);
    QVERIFY2(
        recoveredBright < liftedBright - 2.0,
        qPrintable(QStringLiteral("Expected highlights=-0.8 (%1) < highlights=+0.8 (%2)")
                       .arg(recoveredBright, 0, 'f', 2)
                       .arg(liftedBright, 0, 'f', 2))
    );

    // 2. WbMode Camera (0) -> Temperature (3) incremental patch must emit WbMode + WbTempKelvin + WbTint (3 records).
    sony2fuji_session* session = nullptr;
    QCOMPARE(sony2fuji_session_create(&session), SONY2FUJI_STATUS_OK);
    rawlab::SessionCommitTracker tracker;

    rawlab::SdrDevelopParams camWb{};
    camWb.wbMode = 0u;
    camWb.wbTempKelvin = 5000.0f;
    camWb.wbTint = 15.0f;
    QCOMPARE(tracker.commit(session, camWb), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.committedParams().wbTempKelvin, 6500.0f);
    QCOMPARE(tracker.committedParams().wbTint, 0.0f);

    rawlab::SdrDevelopParams customWb = camWb;
    customWb.wbMode = 3u;  // Temperature
    uint32_t wbRecCount = 0u;
    const std::vector<uint8_t> wbPatch = rawlab::encodeIncrementalPatch(tracker.committedParams(), customWb, &wbRecCount);
    QCOMPARE(wbRecCount, 3u);
    QVERIFY(!wbPatch.empty());
    QCOMPARE(tracker.commit(session, customWb), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.incrementalPatchCount(), 1ull);

    // 3. SessionCommitTracker recovery after invalidation emits a FullSnapshot on next commit.
    tracker.invalidate();
    QVERIFY(!tracker.hasCommitted());
    QCOMPARE(tracker.commit(session, customWb), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.fullSnapshotCount(), 2ull);
    QCOMPARE(sony2fuji_session_destroy(session), SONY2FUJI_STATUS_OK);

    // 4. setActualSize() resets zoom=1.0, pan=0,0, fitMode=false even when already zoomed; effectiveFitScale tracks geometry.
    controller.setZoomScale(2.5);
    controller.panBy(30.0, -20.0);
    QVERIFY(!controller.fitMode());
    QCOMPARE(controller.zoomScale(), 2.5);
    controller.setActualSize();
    QVERIFY(!controller.fitMode());
    QCOMPARE(controller.zoomScale(), 1.0);
    QCOMPARE(controller.panX(), 0.0);
    QCOMPARE(controller.panY(), 0.0);

    viewport.setSize(QSizeF(64.0, 48.0));
    QVERIFY(std::abs(viewport.effectiveFitScale() - 0.5) < 1e-6);
}

QTEST_MAIN(DevelopViewportTests)
#include "develop_viewport_tests.moc"
