#include "Agent/AgentController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/DevelopWorker.h"
#include "Bridge/Loupe/LoupeController.h"
#include "Bridge/Store/PhotoIdentityController.h"
#include "Viewport/LinuxDmabufSurface.h"
#include "Viewport/RawViewportItem.h"
#include "../../Shared/tests/linux_software_egl_dmabuf_probe.h"
#include "sony2fuji_c.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <future>
#include <mutex>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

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

// 当前打开的、位于 directory 里的文件。
QStringList openFilesUnder(const QString& directory) {
    const QString root = QDir(directory).canonicalPath() + QLatin1Char('/');
    QStringList files;
    const QDir fdDir(QStringLiteral("/proc/self/fd"));
    for (const QString& fd : fdDir.entryList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::System)) {
        const QString target = QFile::symLinkTarget(fdDir.filePath(fd));
        if (target.startsWith(root)) files << target.mid(root.size());
    }
    return files;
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

QJsonObject callAgentRpc(const QString& socketPath, const QString& token, const QString& method) {
    auto fut = std::async(std::launch::async, [=]() -> QJsonObject {
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return {};
        struct timeval tv{5, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        struct sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const QByteArray u8 = socketPath.toUtf8();
        if (static_cast<size_t>(u8.size()) >= sizeof(addr.sun_path)) { ::close(fd); return {}; }
        std::memcpy(addr.sun_path, u8.constData(), static_cast<size_t>(u8.size()));
        const socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + u8.size() + 1u);
        if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0) { ::close(fd); return {}; }
        QJsonObject params{{QStringLiteral("_auth"), QJsonObject{{QStringLiteral("token"), token}}}};
        QJsonObject req{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), 1},
                        {QStringLiteral("method"), method}, {QStringLiteral("params"), params}};
        QByteArray line = QJsonDocument(req).toJson(QJsonDocument::Compact) + '\n';
        if (::send(fd, line.constData(), static_cast<size_t>(line.size()), MSG_NOSIGNAL) <= 0) { ::close(fd); return {}; }
        QByteArray resp;
        char buf[4096];
        while (!resp.contains('\n')) {
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            resp.append(buf, static_cast<qsizetype>(n));
        }
        ::close(fd);
        const int nl = resp.indexOf('\n');
        return QJsonDocument::fromJson(nl >= 0 ? resp.left(nl) : resp).object();
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (fut.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready &&
           std::chrono::steady_clock::now() < deadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return fut.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready ? fut.get() : QJsonObject{};
}

}  // namespace

class DmabufZeroCopyTests : public QObject {
    Q_OBJECT

private slots:
    void testCapsAndPoolFdReuse();
    void testNouveauDriverGuardPolicies();
    void testWorkerZeroCopyPixelParityStatsAndFallbacks();
    void testTiledDmabufLoupeRecoveryAndScopes();
    void testLiveXvfbEglZeroCopyImportParityAndFdLeaks();
};

void DmabufZeroCopyTests::testCapsAndPoolFdReuse() {
    if (qEnvironmentVariableIntValue("RAWLAB_DMABUF_LIVE_CHILD") == 1) {
        return;
    }

    const bool expectDmabuf = rawlab::test::softwareEglExpectsDmabuf("dmabuf_zero_copy_tests::caps");
    sony2fuji_gpu_surface_caps_v1 autoCaps{};
    autoCaps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    autoCaps.struct_size = sizeof(autoCaps);
    QCOMPARE(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_AUTO, &autoCaps), SONY2FUJI_STATUS_OK);
    const uint32_t dmabufBit = 1u << static_cast<uint32_t>(SONY2FUJI_GPU_SURFACE_LINUX_DMABUF);
    if (expectDmabuf) {
        QVERIFY((autoCaps.supported_surface_kinds & dmabufBit) != 0u);
    } else {
        QCOMPARE(autoCaps.supported_surface_kinds & dmabufBit, 0u);
    }

    sony2fuji_gpu_surface_caps_v1 forceCaps{};
    forceCaps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    forceCaps.struct_size = sizeof(forceCaps);
    QCOMPARE(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_FORCE, &forceCaps), SONY2FUJI_STATUS_OK);
    if (expectDmabuf) {
        QVERIFY((forceCaps.supported_surface_kinds & dmabufBit) != 0u);
    } else {
        QCOMPARE(forceCaps.supported_surface_kinds & dmabufBit, 0u);
    }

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

    // Verify PoolStorage generation fencing: in-flight buffers acquired before disableGbm()
    // or configureTargetDevice() must be destroyed on release rather than recycled into freeList.
    {
        auto heldBeforeDisable = pool.acquire(256u, 192u, SONY2FUJI_PIXEL_RGBA8);
        QVERIFY(heldBeforeDisable && heldBeforeDisable->isValid());
        pool.disableGbm();
        QCOMPARE(pool.pooledCount(), static_cast<size_t>(0u));
        heldBeforeDisable.reset();
        QCOMPARE(pool.pooledCount(), static_cast<size_t>(0u));

        auto heldBeforeSwitch = pool.acquire(256u, 192u, SONY2FUJI_PIXEL_RGBA8);
        QVERIFY(heldBeforeSwitch && heldBeforeSwitch->isValid());
        pool.configureTargetDevice("/dev/dri/renderD129", false);
        QCOMPARE(pool.pooledCount(), static_cast<size_t>(0u));
        heldBeforeSwitch.reset();
        QCOMPARE(pool.pooledCount(), static_cast<size_t>(0u));
    }

    pool.clear();
    const int fdsAfter = countOpenFds();
    QVERIFY2(fdsAfter - fdsBefore <= 1, qPrintable(QStringLiteral("FD leak=%1").arg(fdsAfter - fdsBefore)));
}

void DmabufZeroCopyTests::testNouveauDriverGuardPolicies() {
    if (qEnvironmentVariableIntValue("RAWLAB_DMABUF_LIVE_CHILD") == 1) {
        return;
    }

    struct EnvGuard {
        QByteArray allow, sw, loader, gallium;
        EnvGuard()
            : allow(qgetenv("RAWLAB_ALLOW_NOUVEAU_GLES")),
              sw(qgetenv("LIBGL_ALWAYS_SOFTWARE")),
              loader(qgetenv("MESA_LOADER_DRIVER_OVERRIDE")),
              gallium(qgetenv("GALLIUM_DRIVER")) {}
        ~EnvGuard() {
            auto restore = [](const char* key, const QByteArray& val) {
                if (val.isNull()) qunsetenv(key);
                else qputenv(key, val);
            };
            restore("RAWLAB_ALLOW_NOUVEAU_GLES", allow);
            restore("LIBGL_ALWAYS_SOFTWARE", sw);
            restore("MESA_LOADER_DRIVER_OVERRIDE", loader);
            restore("GALLIUM_DRIVER", gallium);
        }
    } envGuard;
    qunsetenv("RAWLAB_ALLOW_NOUVEAU_GLES");
    qunsetenv("LIBGL_ALWAYS_SOFTWARE");
    qunsetenv("MESA_LOADER_DRIVER_OVERRIDE");
    qunsetenv("GALLIUM_DRIVER");

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QDir root(tmp.path());
    QVERIFY(root.mkpath(QStringLiteral("drivers/nouveau")));
    QVERIFY(root.mkpath(QStringLiteral("drivers/simpledrm")));
    QVERIFY(root.mkpath(QStringLiteral("drivers/i915")));
    QVERIFY(root.mkpath(QStringLiteral("drivers/nvidia")));
    const QString drmPath = root.filePath(QStringLiteral("drm"));
    QVERIFY(root.mkpath(QStringLiteral("drm")));
    const QByteArray drmPathUtf8 = drmPath.toUtf8();

    auto addNode = [&](const QString& node, const QString& drv) {
        const QString devPath = drmPath + QLatin1Char('/') + node + QStringLiteral("/device");
        QVERIFY(QDir().mkpath(devPath));
        const QByteArray target = root.filePath(QStringLiteral("drivers/") + drv).toUtf8();
        const QByteArray link = (devPath + QStringLiteral("/driver")).toUtf8();
        QCOMPARE(::symlink(target.constData(), link.constData()), 0);
    };

    // Mesa 23+ GL_VENDOR="Mesa", GL_RENDERER="NV117", driver name "nouveau" -> blocked.
    QVERIFY(rawlab::LinuxDmabufSurface::isUnsupportedDriverForDmabuf(
        "nouveau", "Mesa", "NV117", drmPathUtf8.constData()));

    // Kernel driver nouveau only: driver name "zink" allowed; missing extension blocked.
    addNode(QStringLiteral("card0"), QStringLiteral("simpledrm"));
    addNode(QStringLiteral("card1"), QStringLiteral("nouveau"));
    addNode(QStringLiteral("renderD128"), QStringLiteral("nouveau"));
    QVERIFY(!rawlab::LinuxDmabufSurface::isUnsupportedDriverForDmabuf(
        "zink", "Mesa", "zink Vulkan 1.3(NVIDIA GeForce RTX 4070 (NVK))", drmPathUtf8.constData()));
    QVERIFY(rawlab::LinuxDmabufSurface::isUnsupportedDriverForDmabuf(
        nullptr, "Mesa", "NV117", drmPathUtf8.constData()));

    // Hybrid i915 + nouveau: driver name "nouveau" blocked; "iris" allowed.
    addNode(QStringLiteral("card2"), QStringLiteral("i915"));
    QVERIFY(rawlab::LinuxDmabufSurface::isUnsupportedDriverForDmabuf(
        "nouveau", "Mesa", "NV117", drmPathUtf8.constData()));
    QVERIFY(!rawlab::LinuxDmabufSurface::isUnsupportedDriverForDmabuf(
        "iris", "Intel", "Mesa Intel(R) Xe Graphics", drmPathUtf8.constData()));

    // Explicit env override allows Nouveau DMA-BUF testing.
    qputenv("RAWLAB_ALLOW_NOUVEAU_GLES", "1");
    QVERIFY(!rawlab::LinuxDmabufSurface::isUnsupportedDriverForDmabuf(
        "nouveau", "Mesa", "NV117", drmPathUtf8.constData()));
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

    const bool expectDmabuf = rawlab::test::softwareEglExpectsDmabuf("dmabuf_zero_copy_tests::worker");
    // 1. Host buffer baseline (GLES Auto, DMA-BUF disabled)
    const auto hostFrame = runRender(1u, SONY2FUJI_GPU_AUTO, false, false);
    QVERIFY(hostFrame && !hostFrame->image.isNull());
    QVERIFY(hostFrame->dmabuf == nullptr);
    QCOMPARE(hostFrame->backend, static_cast<int>(SONY2FUJI_BACKEND_GLES));
    QVERIFY(hostFrame->hasHistogram && hostFrame->hasClippingMask);

    // 2. Zero-copy DMA-BUF render (or clean host-buffer fallback when software EGL lacks DMA-BUF import)
    const auto zcFrame = runRender(2u, SONY2FUJI_GPU_AUTO, true, false);
    QVERIFY(zcFrame != nullptr);
    QImage readback;
    if (expectDmabuf) {
        QVERIFY(zcFrame->dmabuf && zcFrame->dmabuf->isValid());
        QVERIFY(zcFrame->image.isNull());  // True zero CPU QImage copy on worker!
        QVERIFY(worker.zeroCopyFrameCount() >= 1u);
        readback = zcFrame->resolveCpuImage();
    } else {
        QVERIFY(zcFrame->dmabuf == nullptr);
        QVERIFY(!zcFrame->image.isNull());
        QCOMPARE(worker.zeroCopyFrameCount(), static_cast<uint64_t>(0u));
        readback = zcFrame->image;
    }
    QCOMPARE(zcFrame->backend, static_cast<int>(SONY2FUJI_BACKEND_GLES));
    QCOMPARE(zcFrame->frameWidth(), hostFrame->frameWidth());
    QCOMPARE(zcFrame->frameHeight(), hostFrame->frameHeight());
    QVERIFY(zcFrame->hasHistogram && zcFrame->hasClippingMask);
    QCOMPARE(zcFrame->rgbBins, hostFrame->rgbBins);
    QCOMPARE(zcFrame->shadowClipPixels, hostFrame->shadowClipPixels);
    QCOMPARE(zcFrame->highlightClipPixels, hostFrame->highlightClipPixels);
    QCOMPARE(maxImageChannelDiff(zcFrame->clippingMaskImage, hostFrame->clippingMaskImage), 0);

    QVERIFY(!readback.isNull());
    QCOMPARE(maxImageChannelDiff(readback, hostFrame->image), 0);

    // 3. GPU_OFF bypasses DMA-BUF cleanly and runs CPU
    const auto offFrame = runRender(3u, SONY2FUJI_GPU_OFF, true, false);
    QVERIFY(offFrame && offFrame->dmabuf == nullptr && !offFrame->image.isNull());
    QCOMPARE(offFrame->backend, static_cast<int>(SONY2FUJI_BACKEND_CPU));
    QVERIFY(maxImageChannelDiff(readback, offFrame->image) <= 2);

    // 4. Soft-proofing CPU display transform falls back seamlessly to host buffer in GPU_AUTO and preserves gamut backup
    const auto spFrame = runRender(4u, SONY2FUJI_GPU_AUTO, true, true);
    QVERIFY(spFrame && spFrame->dmabuf == nullptr && !spFrame->image.isNull());
    QVERIFY(!spFrame->gamutImage.isNull());

    // 4b. GPU_FORCE with progressive Stage-1 and non-default geometry crop succeeds cleanly on GLES without false HardError
    {
        {
            std::lock_guard<std::mutex> lock(mtx);
            lastFrame.reset();
            lastError.clear();
        }
        worker.setForceDmabufForTest(true);
        rawlab::DevelopJob forceJob{};
        forceJob.type = rawlab::DevelopJob::Type::Render;
        forceJob.photoEpoch = 2u;
        forceJob.paramEpoch = 5u;
        forceJob.photoPath = fixtureDngPath().toStdString();
        forceJob.params.exposureEv = 0.25;
        forceJob.params.geometry.cropX = 0.1;
        forceJob.params.geometry.cropY = 0.1;
        forceJob.params.geometry.cropWidth = 0.8;
        forceJob.params.geometry.cropHeight = 0.8;
        forceJob.previewLongEdge = 512u;
        forceJob.allowProgressiveStage1 = true;
        forceJob.gpuMode = SONY2FUJI_GPU_FORCE;
        worker.enqueueRender(std::move(forceJob));
        QVERIFY(worker.waitForIdle(10000));
        std::lock_guard<std::mutex> lock(mtx);
        QVERIFY2(lastError.isEmpty(), qPrintable(lastError));
        QVERIFY(lastFrame && lastFrame->hasPixelPayload());
        QCOMPARE(lastFrame->backend, static_cast<int>(SONY2FUJI_BACKEND_GLES));
    }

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

void DmabufZeroCopyTests::testTiledDmabufLoupeRecoveryAndScopes() {
    if (qEnvironmentVariableIntValue("RAWLAB_DMABUF_LIVE_CHILD") == 1) {
        return;
    }

    // 1. Synthetic tiled (non-linear) DMA-BUF refuses CPU mmap readback
    rawlab::LinuxDmabufPool pool;
    auto tiledBuf = pool.acquire(128u, 96u, SONY2FUJI_PIXEL_RGBA8);
    QVERIFY(tiledBuf && tiledBuf->isValid());
    tiledBuf->hasExplicitModifier = true;
    tiledBuf->drmModifier = 0x0100000000000001ull;
    tiledBuf->isLinearMappable = false;
    auto tiledFrame = std::make_shared<rawlab::RenderedFrame>();
    tiledFrame->dmabuf = tiledBuf;
    QVERIFY(tiledFrame->hasPixelPayload());
    QVERIFY(tiledFrame->resolveCpuImage().isNull());

    // 2. Controller + Loupe + Viewport recovery + JPEG estimate + Agent get_scopes
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-tiled-XXXXXX"));
    QVERIFY(tmp.isValid());
    rawlab::DevelopController ctrl;
    ctrl.setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data")));
    rawlab::RawViewportItem viewport;
    ctrl.attachViewport(&viewport);
    ctrl.attachViewport(&viewport);  // Repeated attach must not duplicate signals

    ctrl.openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u, 10000);
    QVERIFY(ctrl.latestFrame() != nullptr);

    // 2a. Bounded clipping fallback on tiled neutral/compare frames (zero infinite loop)
    ctrl.loupe()->setClippingWarningsEnabled(true);
    ctrl.setComparingBefore(true);
    QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);
    auto tiledNeutral = std::make_shared<rawlab::RenderedFrame>();
    tiledNeutral->dmabuf = tiledBuf;
    tiledNeutral->photoEpoch = ctrl.currentPhotoEpoch();
    tiledNeutral->paramEpoch = ctrl.currentParamEpoch();
    tiledNeutral->isNeutralCompare = true;
    tiledNeutral->hasClippingMask = false;
    QSignalSpy frameReadySpy(&ctrl, &rawlab::DevelopController::frameReady);
    ctrl.loupe()->onFrameSettled(tiledNeutral);
    ctrl.loupe()->onFrameSettled(tiledNeutral);  // Deduplicated: must not loop or re-schedule
    QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);
    QVERIFY2(frameReadySpy.count() <= 2,
             qPrintable(QStringLiteral("Expected bounded neutral clipping fallback, got %1").arg(frameReadySpy.count())));
    ctrl.setComparingBefore(false);
    QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);

    const bool expectDmabuf = rawlab::test::softwareEglExpectsDmabuf("dmabuf_zero_copy_tests::loupe");
    // 2b. Runtime dmabufImportFailed recovery switches worker off DMA-BUF and recovers a host-buffer frame
    ctrl.worker().setForceDmabufForTest(true);
    const quint64 preZcEpoch = ctrl.currentParamEpoch() + 1u;
    ctrl.setExposureEv(0.25, false);
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= preZcEpoch, 10000);
    if (expectDmabuf) {
        QVERIFY(ctrl.latestFrame() && ctrl.latestFrame()->dmabuf && ctrl.latestFrame()->image.isNull());
    } else {
        QVERIFY(ctrl.latestFrame() && ctrl.latestFrame()->dmabuf == nullptr && !ctrl.latestFrame()->image.isNull());
    }
    ctrl.worker().setForceDmabufForTest(false);
    const quint64 beforeRecoverEpoch = ctrl.currentParamEpoch();
    emit viewport.dmabufImportFailed();
    if (expectDmabuf) {
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > beforeRecoverEpoch, 10000);
    } else {
        QCoreApplication::processEvents();
        QCOMPARE(ctrl.settledEpoch(), beforeRecoverEpoch);
    }
    QVERIFY(ctrl.latestFrame() && !ctrl.latestFrame()->image.isNull());

    // 2c. estimateJpegSize and Agent get_scopes succeed on DMA-BUF (or fallback) frames
    ctrl.worker().setForceDmabufForTest(true);
    const quint64 zcScopeEpoch = ctrl.currentParamEpoch() + 1u;
    ctrl.setExposureEv(0.35, false);
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= zcScopeEpoch, 10000);
    if (expectDmabuf) {
        QVERIFY(ctrl.latestFrame() && ctrl.latestFrame()->dmabuf && ctrl.latestFrame()->image.isNull());
    } else {
        QVERIFY(ctrl.latestFrame() && ctrl.latestFrame()->dmabuf == nullptr && !ctrl.latestFrame()->image.isNull());
    }
    const QVariantMap est = ctrl.estimateJpegSize(90, 0, 1024);
    QVERIFY(est.value(QStringLiteral("valid")).toBool());
    QVERIFY(est.value(QStringLiteral("estimatedBytes")).toULongLong() > 0ull);

    QVERIFY(ctrl.agent()->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc")), QStringLiteral("win-dmabuf")));
    const QJsonObject scResp = callAgentRpc(ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("get_scopes"));
    QCOMPARE(scResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("histogram")).toArray().size(), 256);
    ctrl.worker().setForceDmabufForTest(false);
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

    const bool expectDmabuf = rawlab::test::softwareEglExpectsDmabuf("dmabuf_zero_copy_tests::liveXvfb");
    if (expectDmabuf) {
        QTRY_VERIFY_WITH_TIMEOUT(viewport->isDmabufImportCapable(), 10000);
    } else {
        QTest::qWait(200);
        QVERIFY(!viewport->isDmabufImportCapable());
    }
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
    // 编辑库现在长持单个 SQLite 句柄（edits.db / presets.db 及其 -wal/-shm 在进程期间保持打开），
    // 数句柄和截图之前等待自动保存、后台备份和后台指纹补算彻底安静，确认没有额外临时文件或锁文件残留。
    const auto transientFilesUnder = [](const QString& directory) {
        QStringList unexpected;
        for (const QString& rel : openFilesUnder(directory)) {
            const bool isPersistentDb =
                rel == QStringLiteral("Edits/edits.db") ||
                rel == QStringLiteral("Edits/edits.db-wal") ||
                rel == QStringLiteral("Edits/edits.db-shm") ||
                rel == QStringLiteral("Presets/presets.db") ||
                rel == QStringLiteral("Presets/presets.db-wal") ||
                rel == QStringLiteral("Presets/presets.db-shm");
            if (!isPersistentDb) unexpected << rel;
        }
        return unexpected;
    };
    const auto waitForAutosave = [ctrl, &transientFilesUnder] {
        QVERIFY(ctrl->flushPendingSave());
        if (auto* pi = ctrl->photoIdentity()) {
            QVERIFY(pi->waitForPendingBackup(5000));
            QVERIFY(pi->waitForBackfillIdle(5000));
        }
        QTRY_VERIFY2_WITH_TIMEOUT(transientFilesUnder(ctrl->dataDir()).isEmpty(),
                                  qPrintable(transientFilesUnder(ctrl->dataDir()).join(QLatin1Char(' '))), 5000);
    };
    waitForAutosave();
    if (QTest::currentTestFailed()) return;
    QTest::qWait(250);

    // Measure steady-state FDs after pool ring + SQLite WAL + live split EGLImages are warmed up.
    const int fdsWarm = countOpenFds();
    for (int i = 5; i <= 20; ++i) {
        const quint64 targetEpoch = ctrl->currentParamEpoch() + 1u;
        ctrl->setExposureEv(0.02 * static_cast<double>(i), false);
        QTRY_VERIFY_WITH_TIMEOUT(viewport->displayedParamEpoch() >= targetEpoch, 8000);
    }
    waitForAutosave();
    if (QTest::currentTestFailed()) return;
    QTest::qWait(400);
    win->update();
    QTest::qWait(100);

    if (!dmabufDisabled && expectDmabuf) {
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
