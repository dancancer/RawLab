#include "Agent/AgentController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/DevelopWorker.h"
#include "Bridge/Loupe/LoupeController.h"
#include "Viewport/LinuxDmabufSurface.h"
#include "Viewport/RawViewportItem.h"
#include "sony2fuji_c.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace {

QString repoRootPath() {
    return QDir::cleanPath(QString::fromUtf8(RAWLAB_SOURCE_ROOT));
}

QString fixtureDngPath() {
    return QDir(repoRootPath()).filePath(QStringLiteral("lutools/tests/fixtures/bayer-demosaic.dng"));
}

int countOpenFds() {
    const QDir fdDir(QStringLiteral("/proc/self/fd"));
    return fdDir.exists() ? static_cast<int>(fdDir.entryList(QDir::NoDotAndDotDot | QDir::AllEntries).size()) : 0;
}

int maxImageChannelDiff(const QImage& a, const QImage& b, double* outMeanAbs = nullptr) {
    if (a.size() != b.size() || a.isNull() || b.isNull()) return 255;
    const QImage ra = a.format() == QImage::Format_RGBA8888 ? a : a.convertToFormat(QImage::Format_RGBA8888);
    const QImage rb = b.format() == QImage::Format_RGBA8888 ? b : b.convertToFormat(QImage::Format_RGBA8888);
    int maxDiff = 0;
    uint64_t sumAbs = 0u;
    const uint64_t totalChannels = static_cast<uint64_t>(ra.width()) * static_cast<uint64_t>(ra.height()) * 4ull;
    for (int y = 0; y < ra.height(); ++y) {
        const uchar* pa = ra.constScanLine(y);
        const uchar* pb = rb.constScanLine(y);
        for (int x = 0; x < ra.width() * 4; ++x) {
            const int d = std::abs(static_cast<int>(pa[x]) - static_cast<int>(pb[x]));
            maxDiff = std::max(maxDiff, d);
            sumAbs += static_cast<uint64_t>(d);
        }
    }
    if (outMeanAbs) {
        *outMeanAbs = totalChannels > 0u ? static_cast<double>(sumAbs) / static_cast<double>(totalChannels) : 0.0;
    }
    return maxDiff;
}

}  // namespace

class DmabufZeroCopyTests : public QObject {
    Q_OBJECT

private slots:
    void testCapsAndPoolFdReuse();
    void testWorkerZeroCopyPixelParityStatsAndFallbacks();
    void testLiveXvfbEglZeroCopyImportParityAndFdLeaks();
};

void DmabufZeroCopyTests::testCapsAndPoolFdReuse() {
    if (qEnvironmentVariableIntValue("RAWLAB_DMABUF_LIVE_CHILD") == 1) {
        return;
    }

    sony2fuji_gpu_surface_caps_v1 autoCaps{};
    autoCaps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    autoCaps.struct_size = sizeof(autoCaps);
    QCOMPARE(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_AUTO, &autoCaps), SONY2FUJI_STATUS_OK);
    const uint32_t dmabufBit = 1u << static_cast<uint32_t>(SONY2FUJI_GPU_SURFACE_LINUX_DMABUF);
    QVERIFY((autoCaps.supported_surface_kinds & dmabufBit) != 0u);

    sony2fuji_gpu_surface_caps_v1 forceCaps{};
    forceCaps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    forceCaps.struct_size = sizeof(forceCaps);
    QCOMPARE(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_FORCE, &forceCaps), SONY2FUJI_STATUS_OK);
    QVERIFY((forceCaps.supported_surface_kinds & dmabufBit) != 0u);

    sony2fuji_gpu_surface_caps_v1 offCaps{};
    offCaps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    offCaps.struct_size = sizeof(offCaps);
    QCOMPARE(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_OFF, &offCaps), SONY2FUJI_STATUS_OK);
    QCOMPARE(offCaps.supported_surface_kinds, 0u);

    const int fdsBefore = countOpenFds();
    rawlab::LinuxDmabufPool pool;
    int firstFd = -1;
    for (int i = 0; i < 30; ++i) {
        auto buf = pool.acquire(256u, 192u, SONY2FUJI_PIXEL_RGBA8);
        QVERIFY(buf && buf->isValid());
        QVERIFY(buf->strideBytes >= 256u * 4u);
        if (i == 0) {
            firstFd = buf->fd;
        } else {
            QCOMPARE(buf->fd, firstFd);
        }
    }
    QVERIFY(pool.pooledCount() <= rawlab::LinuxDmabufPool::kMaxPooledBuffers);
    const int fdsDuring = countOpenFds();
    QVERIFY2(fdsDuring - fdsBefore <= 6, qPrintable(QStringLiteral("FD growth=%1").arg(fdsDuring - fdsBefore)));
    pool.clear();
    const int fdsAfter = countOpenFds();
    QVERIFY2(fdsAfter - fdsBefore <= 1, qPrintable(QStringLiteral("FD leak=%1").arg(fdsAfter - fdsBefore)));
}

void DmabufZeroCopyTests::testWorkerZeroCopyPixelParityStatsAndFallbacks() {
    if (qEnvironmentVariableIntValue("RAWLAB_DMABUF_LIVE_CHILD") == 1) {
        return;
    }

    std::mutex mtx;
    std::shared_ptr<const rawlab::RenderedFrame> lastFrame;
    QString lastError;
    rawlab::DevelopWorker worker(
        [&](std::shared_ptr<const rawlab::RenderedFrame> frame) {
            std::lock_guard<std::mutex> lock(mtx);
            lastFrame = std::move(frame);
        },
        [&](uint64_t, uint64_t, const QString& err) {
            std::lock_guard<std::mutex> lock(mtx);
            lastError = err;
        }
    );

    auto runRender = [&](uint64_t paramEpoch, sony2fuji_gpu_mode mode, bool forceDmabuf, bool softProof)
        -> std::shared_ptr<const rawlab::RenderedFrame> {
        {
            std::lock_guard<std::mutex> lock(mtx);
            lastFrame.reset();
            lastError.clear();
        }
        worker.setForceDmabufForTest(forceDmabuf);
        rawlab::DevelopJob job{};
        job.type = rawlab::DevelopJob::Type::Render;
        job.photoEpoch = 1u;
        job.paramEpoch = paramEpoch;
        job.photoPath = fixtureDngPath().toStdString();
        job.params.exposureEv = 0.35;
        job.params.contrast = 0.12;
        job.previewLongEdge = 512u;
        job.computeClippingMask = true;
        job.gpuMode = mode;
        if (softProof) {
            job.colorPipeline.needsProofTransform = true;
            job.colorPipeline.needsMonitorTransform = true;
            job.colorPipeline.monitorColorSpace = QColorSpace(QColorSpace::DisplayP3);
        }
        worker.enqueueRender(std::move(job));
        if (!worker.waitForIdle(10000)) return {};
        std::lock_guard<std::mutex> lock(mtx);
        return lastFrame;
    };

    // 1. Host buffer baseline (GLES Auto, DMA-BUF disabled)
    const auto hostFrame = runRender(1u, SONY2FUJI_GPU_AUTO, false, false);
    QVERIFY(hostFrame && !hostFrame->image.isNull());
    QVERIFY(hostFrame->dmabuf == nullptr);
    QCOMPARE(hostFrame->backend, static_cast<int>(SONY2FUJI_BACKEND_GLES));
    QVERIFY(hostFrame->hasHistogram && hostFrame->hasClippingMask);

    // 2. Zero-copy DMA-BUF render (GLES Auto, DMA-BUF forced on worker)
    const auto zcFrame = runRender(2u, SONY2FUJI_GPU_AUTO, true, false);
    QVERIFY(zcFrame != nullptr);
    QVERIFY(zcFrame->dmabuf && zcFrame->dmabuf->isValid());
    QVERIFY(zcFrame->image.isNull());  // True zero CPU QImage copy on worker!
    QVERIFY(worker.zeroCopyFrameCount() >= 1u);
    QCOMPARE(zcFrame->backend, static_cast<int>(SONY2FUJI_BACKEND_GLES));
    QCOMPARE(zcFrame->frameWidth(), hostFrame->frameWidth());
    QCOMPARE(zcFrame->frameHeight(), hostFrame->frameHeight());
    QVERIFY(zcFrame->hasHistogram && zcFrame->hasClippingMask);
    QCOMPARE(zcFrame->rgbBins, hostFrame->rgbBins);
    QCOMPARE(zcFrame->shadowClipPixels, hostFrame->shadowClipPixels);
    QCOMPARE(zcFrame->highlightClipPixels, hostFrame->highlightClipPixels);
    QCOMPARE(maxImageChannelDiff(zcFrame->clippingMaskImage, hostFrame->clippingMaskImage), 0);

    const QImage readback = zcFrame->resolveCpuImage();
    QVERIFY(!readback.isNull());
    QCOMPARE(maxImageChannelDiff(readback, hostFrame->image), 0);

    // 3. GPU_OFF bypasses DMA-BUF cleanly and runs CPU
    const auto offFrame = runRender(3u, SONY2FUJI_GPU_OFF, true, false);
    QVERIFY(offFrame && offFrame->dmabuf == nullptr && !offFrame->image.isNull());
    QCOMPARE(offFrame->backend, static_cast<int>(SONY2FUJI_BACKEND_CPU));
    QVERIFY(maxImageChannelDiff(readback, offFrame->image) <= 2);

    // 4. Soft-proofing CPU display transform falls back seamlessly to host buffer in GPU_AUTO
    const auto spFrame = runRender(4u, SONY2FUJI_GPU_AUTO, true, true);
    QVERIFY(spFrame && spFrame->dmabuf == nullptr && !spFrame->image.isNull());

    // 5. GPU_FORCE rejects invalid surface descriptors cleanly without faking CPU success
    sony2fuji_session* forceSess = nullptr;
    QCOMPARE(sony2fuji_session_create(&forceSess), SONY2FUJI_STATUS_OK);
    sony2fuji_gpu_config gcfg{};
    gcfg.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gcfg.struct_size = sizeof(gcfg);
    gcfg.mode = SONY2FUJI_GPU_FORCE;
    QCOMPARE(sony2fuji_session_set_gpu_config(forceSess, &gcfg), SONY2FUJI_STATUS_OK);
    std::vector<uint8_t> rgb(32u * 32u * 3u, 128u);
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_BUFFER;
    opts.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    opts.input_pixels = rgb.data();
    opts.input_width = 32u;
    opts.input_height = 32u;
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.size_mode = SONY2FUJI_SIZE_EXACT;
    opts.target_width = 32u;
    opts.target_height = 32u;
    opts.output_target = SONY2FUJI_TARGET_GPU_SURFACE;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    int32_t badFd = -1;
    sony2fuji_gpu_surface_desc_v1 badDesc{};
    badDesc.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    badDesc.struct_size = sizeof(badDesc);
    badDesc.surface_kind = SONY2FUJI_GPU_SURFACE_LINUX_DMABUF;
    badDesc.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    badDesc.width = 32u;
    badDesc.height = 32u;
    badDesc.stride_bytes = 32u * 4u;
    badDesc.native_handle = &badFd;
    QCOMPARE(sony2fuji_session_render_surface(forceSess, &opts, nullptr, &badDesc, nullptr, nullptr),
             SONY2FUJI_STATUS_UNSUPPORTED);
    sony2fuji_session_destroy(forceSess);
}

void DmabufZeroCopyTests::testLiveXvfbEglZeroCopyImportParityAndFdLeaks() {
    if (qEnvironmentVariableIntValue("RAWLAB_DMABUF_LIVE_CHILD") != 1) {
        const QString xvfbRun = QStandardPaths::findExecutable(QStringLiteral("xvfb-run"));
        if (xvfbRun.isEmpty()) {
            QSKIP("xvfb-run unavailable for live xcb_egl QQuickWindow zero-copy verification");
        }
        QTemporaryDir tmp(QStringLiteral("/tmp/rl-dmabuf-XXXXXX"));
        QVERIFY(tmp.isValid());
        const QString zcShot = QDir(tmp.path()).filePath(QStringLiteral("zc.png"));
        const QString bufShot = QDir(tmp.path()).filePath(QStringLiteral("buf.png"));

        auto runChild = [&](bool disableDmabuf, const QString& outPng) {
            QProcess proc;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("xcb"));
            env.insert(QStringLiteral("QT_XCB_GL_INTEGRATION"), QStringLiteral("xcb_egl"));
            env.insert(QStringLiteral("LIBGL_ALWAYS_SOFTWARE"), QStringLiteral("1"));
            env.insert(QStringLiteral("RAWLAB_DMABUF_LIVE_CHILD"), QStringLiteral("1"));
            env.insert(QStringLiteral("RAWLAB_DMABUF_GRAB_OUT"), outPng);
            env.insert(QStringLiteral("RAWLAB_DATA_DIR"), QDir(tmp.path()).filePath(disableDmabuf ? QStringLiteral("d_buf") : QStringLiteral("d_zc")));
            if (disableDmabuf) env.insert(QStringLiteral("RAWLAB_DISABLE_DMABUF"), QStringLiteral("1"));
            else env.remove(QStringLiteral("RAWLAB_DISABLE_DMABUF"));
            proc.setProcessEnvironment(env);
            proc.start(xvfbRun, {
                QStringLiteral("-a"),
                QStringLiteral("-s"), QStringLiteral("-screen 0 1280x800x24"),
                QCoreApplication::applicationFilePath(),
                QStringLiteral("testLiveXvfbEglZeroCopyImportParityAndFdLeaks")
            });
            QVERIFY(proc.waitForStarted(10000));
            QVERIFY2(proc.waitForFinished(45000), qPrintable(QString::fromUtf8(proc.readAllStandardError())));
            QVERIFY2(proc.exitCode() == 0,
                     qPrintable(QString::fromUtf8(proc.readAllStandardOutput() + proc.readAllStandardError())));
        };

        runChild(false, zcShot);
        runChild(true, bufShot);

        const QImage zcImg(zcShot);
        const QImage bufImg(bufShot);
        QVERIFY(!zcImg.isNull() && !bufImg.isNull());
        QCOMPARE(zcImg.size(), bufImg.size());
        double fullMean = 0.0;
        const int fullDiff = maxImageChannelDiff(zcImg, bufImg, &fullMean);
        const QRect vpRegion(280, 90, 420, 480);
        double vpMean = 0.0;
        const int vpDiff = maxImageChannelDiff(zcImg.copy(vpRegion), bufImg.copy(vpRegion), &vpMean);
        QVERIFY2(vpDiff <= 1, qPrintable(QStringLiteral("Viewport region DMA-BUF vs Buffer max diff=%1 mean=%2")
                                             .arg(vpDiff).arg(vpMean, 0, 'f', 4)));
        QVERIFY2(fullDiff <= 2 && fullMean < 0.02,
                 qPrintable(QStringLiteral("Full window DMA-BUF vs Buffer max diff=%1 mean=%2")
                                .arg(fullDiff).arg(fullMean, 0, 'f', 4)));
        return;
    }

    // Running live inside Xvfb xcb_egl
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
    QVERIFY(!engine.rootObjects().isEmpty());
    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    QVERIFY(win != nullptr);
    win->resize(1024, 720);
    win->show();
    auto* ctrl = win->property("controller").value<rawlab::DevelopController*>();
    auto* viewport = win->property("viewport").value<rawlab::RawViewportItem*>();
    QVERIFY(ctrl != nullptr && viewport != nullptr);

    QTRY_VERIFY_WITH_TIMEOUT(viewport->isDmabufImportCapable(), 10000);
    ctrl->openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() > 0u, 10000);

    const bool dmabufDisabled = (qEnvironmentVariableIntValue("RAWLAB_DISABLE_DMABUF") == 1);
    ctrl->loupe()->setClippingWarningsEnabled(true);
    ctrl->loupe()->setSplitCompareActive(true);
    for (int i = 1; i <= 4; ++i) {
        const quint64 targetEpoch = ctrl->currentParamEpoch() + 1u;
        ctrl->setExposureEv(0.02 * static_cast<double>(i), false);
        QTRY_VERIFY_WITH_TIMEOUT(viewport->displayedParamEpoch() >= targetEpoch, 8000);
    }
    QTRY_VERIFY_WITH_TIMEOUT(viewport->hasCompareFrame(), 8000);
    QTest::qWait(250);

    // Measure steady-state FDs after pool ring + SQLite WAL + live split EGLImages are warmed up.
    const int fdsWarm = countOpenFds();
    for (int i = 5; i <= 20; ++i) {
        const quint64 targetEpoch = ctrl->currentParamEpoch() + 1u;
        ctrl->setExposureEv(0.02 * static_cast<double>(i), false);
        QTRY_VERIFY_WITH_TIMEOUT(viewport->displayedParamEpoch() >= targetEpoch, 8000);
    }
    QTest::qWait(400);
    win->update();
    QTest::qWait(100);

    if (!dmabufDisabled) {
        QVERIFY2(viewport->zeroCopyUploadCount() >= 10u,
                 qPrintable(QStringLiteral("Expected >=10 zero-copy uploads, got %1").arg(viewport->zeroCopyUploadCount())));
    } else {
        QCOMPARE(viewport->zeroCopyUploadCount(), 0u);
    }
    const int fdsAfter = countOpenFds();
    QVERIFY2(fdsAfter - fdsWarm <= 4,
             qPrintable(QStringLiteral("Steady-state FD leak across 16 live zero-copy frames: delta=%1").arg(fdsAfter - fdsWarm)));

    const QString outPath = qEnvironmentVariable("RAWLAB_DMABUF_GRAB_OUT");
    if (!outPath.isEmpty()) {
        const QImage grab = win->grabWindow();
        QVERIFY(!grab.isNull());
        QVERIFY(grab.save(outPath));
    }
}

QTEST_MAIN(DmabufZeroCopyTests)
#include "dmabuf_zero_copy_tests.moc"
