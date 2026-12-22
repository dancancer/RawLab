#include "../Bridge/DevelopController.h"
#include "../Bridge/EditStoreBridge.h"
#include "../Workspace/ExternalStoreWatcher.h"
#include "../Workspace/ThumbnailCache.h"
#include "../Workspace/WorkspaceFolderModel.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <cstdlib>
#include <limits.h>
#include <memory>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

QString fixturePath(const QString& name) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(name));
}

QJsonObject buildPosixIdentity(const QString& filePath) {
    char resolved[PATH_MAX];
    const QByteArray utf8 = filePath.toUtf8();
    const char* canonical = ::realpath(utf8.constData(), resolved);
    struct stat st {};
    ::stat(canonical != nullptr ? canonical : utf8.constData(), &st);
    const double modCf = static_cast<double>(static_cast<int64_t>(st.st_mtim.tv_sec) - 978307200LL) +
                         (static_cast<double>(st.st_mtim.tv_nsec) / 1e9);
    QJsonObject obj;
    obj.insert(QStringLiteral("fileNumber"), static_cast<qint64>(st.st_ino));
    obj.insert(QStringLiteral("modified"), modCf);
    obj.insert(QStringLiteral("path"), QString::fromUtf8(canonical != nullptr ? canonical : utf8.constData()));
    obj.insert(QStringLiteral("size"), static_cast<qint64>(st.st_size));
    return obj;
}

bool writeNativeExposureEdit(const QString& dataDir, const QString& photoPath, double exposureEv) {
    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = dataDir.toUtf8();
    if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK ||
        store == nullptr) {
        return false;
    }
    const QString canon = rawlab::WorkspaceFolderModel::canonicalizePath(photoPath);
    QJsonObject settings;
    settings.insert(QStringLiteral("exposure"), exposureEv);
    QJsonObject state;
    state.insert(QStringLiteral("settings"), settings);
    QJsonObject record;
    record.insert(QStringLiteral("identity"), buildPosixIdentity(canon));
    record.insert(QStringLiteral("state"), state);
    const QByteArray keyUtf8 = canon.toUtf8();
    const QByteArray payload = QJsonDocument(record).toJson(QJsonDocument::Compact);
    const sony2fuji_status st = sony2fuji_edits_upsert(store, keyUtf8.constData(), payload.constData());
    sony2fuji_store_close(store);
    return st == SONY2FUJI_STATUS_OK;
}

uint64_t readEditsNotifySeq(const QString& dataDir) {
    sony2fuji_store* store = nullptr;
    uint64_t seq = 0u;
    const QByteArray dirUtf8 = dataDir.toUtf8();
    if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK &&
        store != nullptr) {
        (void)sony2fuji_store_notify_sequence(store, 0, &seq);
        sony2fuji_store_close(store);
    }
    return seq;
}

double qimageMeanLuma(const QImage& img) {
    if (img.isNull()) return -1.0;
    const QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);
    double sum = 0.0;
    const qsizetype count = static_cast<qsizetype>(rgba.width()) * static_cast<qsizetype>(rgba.height());
    for (int y = 0; y < rgba.height(); ++y) {
        const uchar* line = rgba.constScanLine(y);
        for (int x = 0; x < rgba.width(); ++x) {
            const int b = x * 4;
            sum += 0.2126 * line[b] + 0.7152 * line[b + 1] + 0.0722 * line[b + 2];
        }
    }
    return count > 0 ? sum / static_cast<double>(count) : -1.0;
}

double frameMeanLuma(const std::shared_ptr<const rawlab::RenderedFrame>& frame) {
    return frame ? qimageMeanLuma(frame->image) : -1.0;
}

void collectThumbnailItems(QQuickItem* item, QList<rawlab::ThumbnailItem*>& out) {
    if (item == nullptr) {
        return;
    }
    if (auto* thumb = qobject_cast<rawlab::ThumbnailItem*>(item)) {
        out.push_back(thumb);
    }
    for (QQuickItem* child : item->childItems()) {
        collectThumbnailItems(child, out);
    }
}

}  // namespace

class WorkspaceHotReloadTests : public QObject {
    Q_OBJECT

private slots:
    void init() {
        testDataDir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(testDataDir_->isValid());
        qputenv("RAWLAB_DATA_DIR", testDataDir_->path().toUtf8());
        rawlab::ThumbnailCache::shared().clearAll();
    }

    void cleanup() {
        rawlab::ThumbnailCache::shared().clearAll();
        qunsetenv("RAWLAB_DATA_DIR");
        testDataDir_.reset();
    }

    void multiRootWorkspacePersistenceSidecarAndEditedBadge() {
        QTemporaryDir wsDir;
        QVERIFY(wsDir.isValid());
        const QString rootA = wsDir.filePath(QStringLiteral("rootA"));
        const QString subA = wsDir.filePath(QStringLiteral("rootA/sub1"));
        const QString rootB = wsDir.filePath(QStringLiteral("rootB"));
        QVERIFY(QDir().mkpath(subA));
        QVERIFY(QDir().mkpath(rootB));

        const QString rawA = QDir(rootA).filePath(QStringLiteral("sample_a.dng"));
        const QString pngA = QDir(rootA).filePath(QStringLiteral("sample_b.png"));
        const QString pngSub = QDir(subA).filePath(QStringLiteral("nested.png"));
        const QString pngB = QDir(rootB).filePath(QStringLiteral("other.png"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), rawA));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), pngA));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), pngSub));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), pngB));

        QFile xmp(QDir(rootA).filePath(QStringLiteral("sample_a.xmp")));
        QVERIFY(xmp.open(QIODevice::WriteOnly | QIODevice::Truncate));
        xmp.write("<x:xmpmeta/>");
        xmp.close();

        rawlab::DevelopController controller;
        controller.setGpuMode(SONY2FUJI_GPU_OFF);
        controller.addWorkspaceFolder(rootA);
        controller.addWorkspaceFolder(rootB);
        controller.toggleWorkspaceFolderExpanded(rootA);

        const QVariantList nodes = controller.folderTreeNodes();
        QCOMPARE(nodes.size(), 3);
        QCOMPARE(nodes.at(0).toMap().value(QStringLiteral("depth")).toInt(), 0);
        QCOMPARE(nodes.at(0).toMap().value(QStringLiteral("expanded")).toBool(), true);
        QCOMPARE(nodes.at(1).toMap().value(QStringLiteral("depth")).toInt(), 1);
        QCOMPARE(nodes.at(2).toMap().value(QStringLiteral("depth")).toInt(), 0);

        // Verify workspace.json round-trips cleanly across reloads.
        const QString wsJsonPath = QDir(testDataDir_->path()).filePath(QStringLiteral("workspace.json"));
        QVERIFY(QFileInfo::exists(wsJsonPath));
        rawlab::WorkspaceFolderModel reloaded;
        reloaded.setDataDir(testDataDir_->path());
        reloaded.loadWorkspace();
        QCOMPARE(reloaded.rootFolders().size(), 2);
        QCOMPARE(reloaded.folderTreeNodes().size(), 3);

        // Verify sidecar detection & edited badge toggle.
        const QVariantList initialPhotos = controller.folderPhotos();
        QCOMPARE(initialPhotos.size(), 2);
        bool sawRawSidecar = false;
        bool sawPngNoSidecar = false;
        for (const QVariant& item : initialPhotos) {
            const QVariantMap row = item.toMap();
            if (row.value(QStringLiteral("name")).toString() == QStringLiteral("sample_a.dng")) {
                sawRawSidecar = row.value(QStringLiteral("hasSidecar")).toBool();
                QCOMPARE(row.value(QStringLiteral("isEdited")).toBool(), false);
            } else if (row.value(QStringLiteral("name")).toString() == QStringLiteral("sample_b.png")) {
                sawPngNoSidecar = !row.value(QStringLiteral("hasSidecar")).toBool();
            }
        }
        QVERIFY(sawRawSidecar);
        QVERIFY(sawPngNoSidecar);

        controller.openFile(rawA);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        controller.setExposureEv(0.8, false);
        QVERIFY(controller.flushPendingSave());

        bool editedAfterSave = false;
        for (const QVariant& item : controller.folderPhotos()) {
            const QVariantMap row = item.toMap();
            if (row.value(QStringLiteral("name")).toString() == QStringLiteral("sample_a.dng")) {
                editedAfterSave = row.value(QStringLiteral("isEdited")).toBool();
            }
        }
        QVERIFY(editedAfterSave);

        // Verify edits.db contains NO workspace/folder tables.
        QFile dbFile(QDir(testDataDir_->path()).filePath(QStringLiteral("Edits/edits.db")));
        QVERIFY(dbFile.exists());
        QVERIFY(dbFile.open(QIODevice::ReadOnly));
        const QByteArray dbBytes = dbFile.readAll().toLower();
        QVERIFY(!dbBytes.contains("create table workspace"));
        QVERIFY(!dbBytes.contains("create table folders"));
        QVERIFY(!dbBytes.contains("workspace_roots"));

        controller.resetAdjustments();
        QVERIFY(controller.flushPendingSave());
        for (const QVariant& item : controller.folderPhotos()) {
            const QVariantMap row = item.toMap();
            if (row.value(QStringLiteral("name")).toString() == QStringLiteral("sample_a.dng")) {
                QCOMPARE(row.value(QStringLiteral("isEdited")).toBool(), false);
            }
        }

        controller.removeWorkspaceFolder(rootB);
        QCOMPARE(controller.folderTreeNodes().size(), 2);
    }

    void asyncThumbnailCacheDecodesRawAndRasterOffUiThread() {
        QTemporaryDir photoDir;
        QVERIFY(photoDir.isValid());
        const QString rawPath = photoDir.filePath(QStringLiteral("bayer.dng"));
        const QString pngPath = photoDir.filePath(QStringLiteral("raster.png"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), rawPath));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), pngPath));

        QImage rawThumb;
        QImage pngThumb;
        auto& cache = rawlab::ThumbnailCache::shared();
        cache.requestThumbnail(rawPath, 0, testDataDir_->path(), 1u,
                               [&rawThumb](const rawlab::ThumbnailKey&, const QImage& img) { rawThumb = img; });
        cache.requestThumbnail(pngPath, 0, testDataDir_->path(), 2u,
                               [&pngThumb](const rawlab::ThumbnailKey&, const QImage& img) { pngThumb = img; });
        QVERIFY(cache.waitForIdle(15000));
        QVERIFY(!rawThumb.isNull());
        QVERIFY(!pngThumb.isNull());
        QVERIFY(std::max(rawThumb.width(), rawThumb.height()) <= static_cast<int>(rawlab::ThumbnailCache::kThumbnailLongEdge));
        QVERIFY(std::max(pngThumb.width(), pngThumb.height()) <= static_cast<int>(rawlab::ThumbnailCache::kThumbnailLongEdge));
        QVERIFY(qimageMeanLuma(rawThumb) > 2.0);
        QVERIFY(qimageMeanLuma(pngThumb) > 2.0);

        // Verify QML ThumbnailItem loads cleanly with zero QML warnings in Selection mode.
        QQuickStyle::setStyle(QStringLiteral("Basic"));
        QQmlApplicationEngine engine;
        QList<QQmlError> warnings;
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, this,
                         [&warnings](const QList<QQmlError>& list) { warnings.append(list); });
        engine.loadFromModule("RawLabLinux", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        auto* controller = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(controller != nullptr);
        controller->setGpuMode(SONY2FUJI_GPU_OFF);
        controller->openDirectory(photoDir.path());
        QVERIFY(QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("selection"))));

        QTRY_VERIFY_WITH_TIMEOUT(cache.waitForIdle(2000), 10000);
        QTRY_VERIFY_WITH_TIMEOUT([window]() {
            (void)window->grabWindow();
            QList<rawlab::ThumbnailItem*> thumbs;
            collectThumbnailItems(window->contentItem(), thumbs);
            int ready = 0;
            for (const auto* item : thumbs) {
                if (item != nullptr && item->hasThumbnail()) {
                    ++ready;
                }
            }
            return ready >= 2;
        }(), 10000);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.isEmpty() ? QString() : warnings.first().toString()));
        window->close();

        cache.invalidatePhoto(rawPath);
        QImage lookupImg;
        QVERIFY(!cache.lookup(rawPath, 0, lookupImg));
    }

    void sixProcessWalConcurrencyContentionAndNotifySequence() {
        QTemporaryDir photoDir;
        QVERIFY(photoDir.isValid());
        QStringList photos;
        for (int i = 0; i < 6; ++i) {
            const QString dst = photoDir.filePath(QStringLiteral("proc_%1.png").arg(i));
            QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), dst));
            photos.push_back(rawlab::WorkspaceFolderModel::canonicalizePath(dst));
        }
        const QString sharedPhoto = photoDir.filePath(QStringLiteral("shared_contention.png"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), sharedPhoto));
        const QString sharedCanon = rawlab::WorkspaceFolderModel::canonicalizePath(sharedPhoto);

        // Initialize DB in parent so WAL journal exists before concurrent forks.
        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), sharedCanon, 0.1));
        const uint64_t seqBefore = readEditsNotifySeq(testDataDir_->path());

        std::vector<pid_t> children;
        children.reserve(6);
        const QString dataDir = testDataDir_->path();
        for (int p = 0; p < 6; ++p) {
            const pid_t pid = ::fork();
            QVERIFY(pid >= 0);
            if (pid == 0) {
                bool ok = true;
                if (p < 3) {
                    rawlab::EditStoreBridge bridge;
                    bridge.setDataDir(dataDir);
                    for (int iter = 0; iter < 15 && ok; ++iter) {
                        rawlab::DarkroomState st{};
                        st.params.exposureEv = 0.1f * static_cast<float>(p + 1) + 0.01f * static_cast<float>(iter);
                        ok = bridge.savePhotoEdit(photos.at(p), st, true, nullptr);
                        if (ok && (iter % 3 == 0)) {
                            ok = bridge.savePhotoEdit(sharedCanon, st, true, nullptr);
                        }
                    }
                } else {
                    for (int iter = 0; iter < 15 && ok; ++iter) {
                        const double ev = -0.1 * static_cast<double>(p) - 0.01 * static_cast<double>(iter);
                        ok = writeNativeExposureEdit(dataDir, photos.at(p), ev);
                        if (ok && (iter % 3 == 0)) {
                            ok = writeNativeExposureEdit(dataDir, sharedCanon, ev);
                        }
                    }
                }
                ::_exit(ok ? 0 : 1);
            }
            children.push_back(pid);
        }

        for (const pid_t child : children) {
            int status = 0;
            QVERIFY(::waitpid(child, &status, 0) == child);
            QVERIFY2(WIFEXITED(status) && WEXITSTATUS(status) == 0, "Child WAL writer process failed");
        }

        const uint64_t seqAfter = readEditsNotifySeq(dataDir);
        QVERIFY2(seqAfter > seqBefore, "Expected .edits.notify sequence to advance under 6-process contention");

        // Verify all 6 distinct keys + shared key exist in native edits.db with zero unusable records.
        sony2fuji_store* store = nullptr;
        const QByteArray dirUtf8 = dataDir.toUtf8();
        QCOMPARE(sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store), SONY2FUJI_STATUS_OK);
        sony2fuji_blob blob{};
        QCOMPARE(sony2fuji_edits_list(store, &blob), SONY2FUJI_STATUS_OK);
        const QJsonDocument listDoc = QJsonDocument::fromJson(
            QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
        );
        sony2fuji_release_blob(&blob);
        sony2fuji_store_close(store);

        QVERIFY(listDoc.isObject());
        QCOMPARE(listDoc.object().value(QStringLiteral("unusable")).toArray().size(), 0);
        QSet<QString> keys;
        for (const QJsonValue& v : listDoc.object().value(QStringLiteral("keys")).toArray()) {
            keys.insert(QDir::cleanPath(v.toString()));
        }
        for (const QString& p : photos) {
            QVERIFY2(keys.contains(p), qPrintable(QStringLiteral("Missing key %1").arg(p)));
        }
        QVERIFY(keys.contains(sharedCanon));

        // Verify edits.json mirror remained syntactically valid JSON under concurrent writes.
        QFile mirrorFile(QDir(dataDir).filePath(QStringLiteral("Edits/edits.json")));
        QVERIFY(mirrorFile.exists());
        QVERIFY(mirrorFile.open(QIODevice::ReadOnly));
        QJsonParseError parseErr{};
        const QJsonDocument mirrorDoc = QJsonDocument::fromJson(mirrorFile.readAll(), &parseErr);
        QCOMPARE(parseErr.error, QJsonParseError::NoError);
        QVERIFY(mirrorDoc.isObject());
    }

    void externalStoreWatcherAutoReloadInFlightDrainAndDraftProtection() {
        QTemporaryDir photoDir;
        QVERIFY(photoDir.isValid());
        const QString rawPath = photoDir.filePath(QStringLiteral("hotreload.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), rawPath));

        rawlab::DevelopController controller;
        controller.setGpuMode(SONY2FUJI_GPU_OFF);
        controller.setPreviewLongEdge(512);
        controller.openFile(rawPath);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        const double lumaNeutral = frameMeanLuma(controller.latestFrame());
        QVERIFY(lumaNeutral > 1.0);

        // Part A: Clean state auto-reloads automatically when external process writes to edits.db.
        const quint64 settledBefore = controller.settledEpoch();
        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), rawPath, 1.6));
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(controller.exposureEv() - 1.6) < 0.01, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > settledBefore, 15000);
        const double lumaExternal = frameMeanLuma(controller.latestFrame());
        QVERIFY2(lumaExternal > lumaNeutral + 12.0, "Expected brighter frame after external +1.6 EV reload");
        QVERIFY(!controller.externalReloadBannerVisible());

        // Part B: Unsaved local draft must NEVER be overwritten; conflict banner appears instead.
        controller.setAutoSaveTimerEnabled(false);
        controller.setExposureEv(0.9, false);
        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), rawPath, -0.7));
        QTRY_VERIFY_WITH_TIMEOUT(controller.externalReloadBannerVisible(), 5000);
        QVERIFY(std::abs(controller.exposureEv() - 0.9) < 0.01);

        // Keeping local draft dismisses banner and commits local +0.9 EV.
        controller.keepLocalDraftOverExternal();
        QVERIFY(!controller.externalReloadBannerVisible());
        QVERIFY(std::abs(controller.exposureEv() - 0.9) < 0.01);

        // Part C: Second external update while dirty -> accepting external reload applies disk state.
        controller.setExposureEv(0.4, false);
        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), rawPath, -1.1));
        QTRY_VERIFY_WITH_TIMEOUT(controller.externalReloadBannerVisible(), 5000);
        QVERIFY(std::abs(controller.exposureEv() - 0.4) < 0.01);
        controller.acceptExternalReload();
        QVERIFY(!controller.externalReloadBannerVisible());
        QVERIFY(std::abs(controller.exposureEv() - (-1.1)) < 0.01);

        // Part D: Async save drain completes cleanly without deadlock or stale state resurrection.
        controller.setAutoSaveTimerEnabled(true);
        controller.setExposureEv(0.35, false);
        QVERIFY(controller.drainPendingSaves(5000));
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(controller.exposureEv() - 0.35) < 0.01, 2000);
    }

private:
    std::unique_ptr<QTemporaryDir> testDataDir_;
};

QTEST_MAIN(WorkspaceHotReloadTests)
#include "workspace_hotreload_tests.moc"
