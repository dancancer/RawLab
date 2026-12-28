#include "../Bridge/DevelopController.h"
#include "../Bridge/EditStoreBridge.h"
#include "../Workspace/ExternalStoreWatcher.h"
#include "../Workspace/ThumbnailCache.h"
#include "../Workspace/WorkspaceFolderModel.h"
#include "sony2fuji_c.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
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
#include <cstring>
#include <fcntl.h>
#include <limits.h>
#include <memory>
#include <sys/stat.h>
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

bool hardDeleteNativeEdit(const QString& dataDir, const QString& photoPath) {
    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = dataDir.toUtf8();
    if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK ||
        store == nullptr) {
        return false;
    }
    const QString canon = rawlab::WorkspaceFolderModel::canonicalizePath(photoPath);
    const QByteArray keyUtf8 = canon.toUtf8();
    const sony2fuji_status st = sony2fuji_edits_delete(store, keyUtf8.constData(), 0, 1);
    sony2fuji_store_close(store);
    return st == SONY2FUJI_STATUS_OK;
}

uint64_t readEditsNotifySeq(const QString& dataDir) {
    return rawlab::EditStoreBridge::readNotifyFileSequence(
        QDir(dataDir).filePath(QStringLiteral("Edits/.edits.notify"))
    );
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

void collectVisibleThumbnailItems(QQuickItem* item, QList<rawlab::ThumbnailItem*>& out) {
    if (item == nullptr || !item->isVisible()) {
        return;
    }
    if (auto* thumb = qobject_cast<rawlab::ThumbnailItem*>(item)) {
        out.push_back(thumb);
    }
    for (QQuickItem* child : item->childItems()) {
        collectVisibleThumbnailItems(child, out);
    }
}

int runWalWorkerMode(int argc, char* argv[]) {
    if (argc < 7) {
        return 2;
    }
    QCoreApplication app(argc, argv);
    const QString dataDir = QString::fromLocal8Bit(argv[2]);
    const QString mode = QString::fromLocal8Bit(argv[3]);
    const QString ownPhoto = QString::fromLocal8Bit(argv[4]);
    const QString sharedPhoto = QString::fromLocal8Bit(argv[5]);
    const int idx = std::atoi(argv[6]);

    bool ok = true;
    if (mode == QStringLiteral("bridge")) {
        rawlab::EditStoreBridge bridge;
        bridge.setDataDir(dataDir);
        for (int iter = 0; iter < 15 && ok; ++iter) {
            rawlab::DarkroomState st{};
            st.params.exposureEv = 0.1f * static_cast<float>(idx + 1) + 0.01f * static_cast<float>(iter);
            ok = bridge.savePhotoEdit(ownPhoto, st, true, nullptr);
            if (ok && (iter % 3 == 0)) {
                ok = bridge.savePhotoEdit(sharedPhoto, st, true, nullptr);
            }
        }
    } else {
        for (int iter = 0; iter < 15 && ok; ++iter) {
            const double ev = -0.1 * static_cast<double>(idx) - 0.01 * static_cast<double>(iter);
            ok = writeNativeExposureEdit(dataDir, ownPhoto, ev);
            if (ok && (iter % 3 == 0)) {
                ok = writeNativeExposureEdit(dataDir, sharedPhoto, ev);
            }
        }
    }
    return ok ? 0 : 1;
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
        (void)rawlab::ThumbnailCache::shared().waitForIdle(5000);
        qunsetenv("RAWLAB_DATA_DIR");
        testDataDir_.reset();
    }

    void storePollRereadsTheEditsFileOnlyWhenItChanged() {
        QVERIFY(QDir(testDataDir_->path()).mkpath(QStringLiteral("Edits")));
        const QByteArray path = testDataDir_->filePath(QStringLiteral("Edits/edits.json")).toUtf8();
        const auto writeWithMtime = [&](const QByteArray& bytes, time_t seconds) {
            QFile file(QString::fromUtf8(path));
            const bool written = file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
            file.close();
            const timespec times[2] = {{seconds, 0}, {seconds, 0}};
            return written && ::utimensat(AT_FDCWD, path.constData(), times, 0) == 0;
        };
        const auto sha = [](const QByteArray& bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256); };
        rawlab::ExternalStoreWatcher watcher;
        watcher.setEnabled(false);
        watcher.setDataDir(testDataDir_->path());
        QVERIFY(writeWithMtime("AAAA", 1000));
        QCOMPARE(watcher.captureCurrentStamp().editsJsonSha256, sha("AAAA"));
        // 内容换了但文件标识不变：仍得到旧哈希，说明没有重读文件。
        QVERIFY(writeWithMtime("BBBB", 1000));
        QCOMPARE(watcher.captureCurrentStamp().editsJsonSha256, sha("AAAA"));
        QVERIFY(writeWithMtime("BBBB", 1001));
        QCOMPARE(watcher.captureCurrentStamp().editsJsonSha256, sha("BBBB"));
        QVERIFY(writeWithMtime("CCCCC", 1001));
        QCOMPARE(watcher.captureCurrentStamp().editsJsonSha256, sha("CCCCC"));
        QVERIFY(QFile::remove(QString::fromUtf8(path)));
        QVERIFY(watcher.captureCurrentStamp().editsJsonSha256.isEmpty());
    }

    void multiRootWorkspacePersistenceSidecarAndEditedBadge() {
        QTemporaryDir wsDir;
        QVERIFY(wsDir.isValid());
        const QString rootA = wsDir.filePath(QStringLiteral("rootA"));
        const QString subA = wsDir.filePath(QStringLiteral("rootA/sub1"));
        const QString deepA = wsDir.filePath(QStringLiteral("rootA/sub1/deep"));
        const QString rootB = wsDir.filePath(QStringLiteral("rootB"));
        QVERIFY(QDir().mkpath(deepA));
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
        controller.toggleWorkspaceFolderExpanded(subA);

        const QVariantList nodes = controller.folderTreeNodes();
        QCOMPARE(nodes.size(), 4);
        QCOMPARE(nodes.at(0).toMap().value(QStringLiteral("depth")).toInt(), 0);
        QCOMPARE(nodes.at(1).toMap().value(QStringLiteral("depth")).toInt(), 1);
        QCOMPARE(nodes.at(2).toMap().value(QStringLiteral("depth")).toInt(), 2);
        QCOMPARE(nodes.at(3).toMap().value(QStringLiteral("depth")).toInt(), 0);

        const QString wsJsonPath = QDir(testDataDir_->path()).filePath(QStringLiteral("workspace.json"));
        QVERIFY(QFileInfo::exists(wsJsonPath));
        rawlab::WorkspaceFolderModel reloaded;
        reloaded.setDataDir(testDataDir_->path());
        reloaded.loadWorkspace();
        QCOMPARE(reloaded.rootFolders().size(), 2);
        QCOMPARE(reloaded.folderTreeNodes().size(), 4);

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

        // Removing rootA must prune all descendant expandedPaths_ from workspace.json.
        controller.removeWorkspaceFolder(rootA);
        QCOMPARE(controller.folderTreeNodes().size(), 1);
        QFile wsFile(wsJsonPath);
        QVERIFY(wsFile.open(QIODevice::ReadOnly));
        const QJsonDocument wsDoc = QJsonDocument::fromJson(wsFile.readAll());
        QCOMPARE(wsDoc.object().value(QStringLiteral("expanded")).toArray().size(), 0);
    }

    void asyncThumbnailCacheDecodesRawAndRasterOffUiThread() {
        QTemporaryDir photoDir;
        QVERIFY(photoDir.isValid());
        const QString rawPath = photoDir.filePath(QStringLiteral("bayer.dng"));
        const QString pngPath = photoDir.filePath(QStringLiteral("raster.png"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), rawPath));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), pngPath));

        QImage neutralRawThumb;
        QImage pngThumb;
        auto& cache = rawlab::ThumbnailCache::shared();
        cache.requestThumbnail(rawPath, 0, testDataDir_->path(), 1u,
                               [&neutralRawThumb](const rawlab::ThumbnailKey&, const QImage& img) { neutralRawThumb = img; });
        cache.requestThumbnail(pngPath, 0, testDataDir_->path(), 2u,
                               [&pngThumb](const rawlab::ThumbnailKey&, const QImage& img) { pngThumb = img; });
        QVERIFY(cache.waitForIdle(15000));
        QVERIFY(!neutralRawThumb.isNull());
        QVERIFY(!pngThumb.isNull());
        QVERIFY(std::max(neutralRawThumb.width(), neutralRawThumb.height()) <=
                static_cast<int>(rawlab::ThumbnailCache::kThumbnailLongEdge));
        QVERIFY(std::max(pngThumb.width(), pngThumb.height()) <=
                static_cast<int>(rawlab::ThumbnailCache::kThumbnailLongEdge));
        const double neutralLuma = qimageMeanLuma(neutralRawThumb);
        QVERIFY(neutralLuma > 2.0);
        QVERIFY(qimageMeanLuma(pngThumb) > 2.0);

        // Persist +1.8 EV edit on rawPath, clear cache, and verify QML SelectionContactSheet
        // asynchronously decodes the EDITED thumbnail (not neutral!) via componentComplete + dataDir key.
        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), rawPath, 1.8));
        cache.clearAll();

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

        auto thumbsReady = [window, &cache]() {
            (void)window->grabWindow();
            (void)cache.waitForIdle(500);
            QCoreApplication::processEvents();
            QList<rawlab::ThumbnailItem*> thumbs;
            collectVisibleThumbnailItems(window->contentItem(), thumbs);
            int ready = 0;
            for (const auto* item : thumbs) {
                if (item != nullptr && item->hasThumbnail()) {
                    ++ready;
                }
            }
            return ready >= 2;
        };
        QTRY_VERIFY_WITH_TIMEOUT(thumbsReady(), 15000);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.isEmpty() ? QString() : warnings.first().toString()));

        QImage editedCached;
        QVERIFY(cache.lookup(rawPath, 1, testDataDir_->path(), editedCached));
        QVERIFY2(qimageMeanLuma(editedCached) > neutralLuma + 12.0,
                 "Edited QML ThumbnailItem must render brightened edited pixels, not neutral");
        window->close();

        cache.invalidatePhoto(rawPath);
        QImage lookupImg;
        QVERIFY(!cache.lookup(rawPath, 1, testDataDir_->path(), lookupImg));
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

        const QString dataDir = testDataDir_->path();
        QVERIFY(writeNativeExposureEdit(dataDir, sharedCanon, 0.1));
        const uint64_t seqBefore = readEditsNotifySeq(dataDir);

        // Launch 6 real isolated OS child processes via QProcess (clean single-threaded address space).
        const QString exePath = QCoreApplication::applicationFilePath();
        std::vector<std::unique_ptr<QProcess>> procs;
        procs.reserve(6);
        for (int p = 0; p < 6; ++p) {
            auto proc = std::make_unique<QProcess>();
            const QString mode = (p < 3) ? QStringLiteral("bridge") : QStringLiteral("native");
            proc->start(exePath, {
                QStringLiteral("--wal-worker"),
                dataDir,
                mode,
                photos.at(p),
                sharedCanon,
                QString::number(p)
            });
            QVERIFY2(proc->waitForStarted(10000), "Failed to start WAL worker process");
            procs.push_back(std::move(proc));
        }

        for (auto& proc : procs) {
            QVERIFY2(proc->waitForFinished(30000), "WAL worker process timed out");
            QVERIFY2(proc->exitStatus() == QProcess::NormalExit && proc->exitCode() == 0,
                     qPrintable(QString::fromUtf8(proc->readAllStandardError())));
        }

        const uint64_t seqAfter = readEditsNotifySeq(dataDir);
        QVERIFY2(seqAfter > seqBefore, "Expected .edits.notify sequence to advance under 6-process contention");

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

        QFile mirrorFile(QDir(dataDir).filePath(QStringLiteral("Edits/edits.json")));
        QVERIFY(mirrorFile.exists());
        QVERIFY(mirrorFile.open(QIODevice::ReadOnly));
        QJsonParseError parseErr{};
        const QJsonDocument mirrorDoc = QJsonDocument::fromJson(mirrorFile.readAll(), &parseErr);
        QCOMPARE(parseErr.error, QJsonParseError::NoError);
        QVERIFY(mirrorDoc.isObject());
    }

    void multiPhotoAsyncQueueAndExternalDeleteAndConflictGuard() {
        QTemporaryDir photoDir;
        QVERIFY(photoDir.isValid());
        const QString photoA = photoDir.filePath(QStringLiteral("photo_a.png"));
        const QString photoB = photoDir.filePath(QStringLiteral("photo_b.png"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), photoA));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), photoB));

        // 1. Multi-photo enqueueSaveAsync must NOT drop photoA when photoB is queued immediately after.
        rawlab::EditStoreBridge bridge;
        bridge.setDataDir(testDataDir_->path());
        rawlab::DarkroomState stA{};
        stA.params.exposureEv = 1.25f;
        rawlab::DarkroomState stB{};
        stB.params.exposureEv = -0.85f;
        bridge.enqueueSaveAsync(photoA, stA, true);
        bridge.enqueueSaveAsync(photoB, stB, true);
        QVERIFY(bridge.drainPendingSaves(5000));

        rawlab::CatalogRepository catalog;
        rawlab::DarkroomState loadedA{};
        rawlab::DarkroomState loadedB{};
        QVERIFY(bridge.loadPhotoEdit(photoA, catalog, loadedA, nullptr, true));
        QVERIFY(bridge.loadPhotoEdit(photoB, catalog, loadedB, nullptr, true));
        QVERIFY(std::abs(loadedA.params.exposureEv - 1.25f) < 0.01f);
        QVERIFY(std::abs(loadedB.params.exposureEv - (-0.85f)) < 0.01f);

        // 2. External hard-delete in edits.db must reset editor & clear isEdited even when stale edits.json remains.
        rawlab::DevelopController controller;
        controller.setGpuMode(SONY2FUJI_GPU_OFF);
        controller.setPreviewLongEdge(256);
        controller.openFile(photoA);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        QVERIFY(std::abs(controller.exposureEv() - 1.25) < 0.01);

        QVERIFY(hardDeleteNativeEdit(testDataDir_->path(), photoA));
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(controller.exposureEv() - 0.0) < 0.01, 5000);
        for (const QVariant& item : controller.folderPhotos()) {
            const QVariantMap row = item.toMap();
            if (row.value(QStringLiteral("name")).toString() == QStringLiteral("photo_a.png")) {
                QCOMPARE(row.value(QStringLiteral("isEdited")).toBool(), false);
            }
        }

        // 2b. Saving sibling photoB (rewriting edits.json AFTER .edits.notify) must NEVER resurrect
        // hard-deleted photoA badge or roll back photoB/CLI edits on fresh bridge/model restart!
        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), photoB, 2.0));
        rawlab::DarkroomState stSibling{};
        stSibling.params.exposureEv = 0.5f;
        const QString photoC = photoDir.filePath(QStringLiteral("photo_c.png"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), photoC));
        QVERIFY(bridge.savePhotoEdit(photoC, stSibling, true));

        rawlab::WorkspaceFolderModel freshModel;
        freshModel.setDataDir(testDataDir_->path());
        freshModel.selectFolder(photoDir.path());
        for (const QVariant& item : freshModel.folderPhotos()) {
            const QVariantMap row = item.toMap();
            if (row.value(QStringLiteral("name")).toString() == QStringLiteral("photo_a.png")) {
                QCOMPARE(row.value(QStringLiteral("isEdited")).toBool(), false);
            }
        }
        rawlab::EditStoreBridge freshBridge;
        freshBridge.setDataDir(testDataDir_->path());
        rawlab::DarkroomState checkDeletedA{};
        QVERIFY2(!freshBridge.loadPhotoEdit(photoA, catalog, checkDeletedA, nullptr, false),
                 "Sibling save rewriting edits.json must not resurrect hard-deleted photoA");
        rawlab::DarkroomState checkCliB{};
        QVERIFY(freshBridge.loadPhotoEdit(photoB, catalog, checkCliB, nullptr, false));
        QVERIFY2(std::abs(checkCliB.params.exposureEv - 2.0f) < 0.01f,
                 "Sibling save rewriting edits.json must not roll back CLI edit on photoB");

        // 3. Tweaking a slider while conflict banner is visible must NOT auto-save over external edit on disk.
        controller.setAutoSaveTimerEnabled(false);
        controller.setExposureEv(0.7, false);
        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), photoA, -0.9));
        QTRY_VERIFY_WITH_TIMEOUT(controller.externalReloadBannerVisible(), 5000);

        controller.setAutoSaveTimerEnabled(true);
        controller.setContrast(0.3, false);
        QTest::qWait(450);
        QVERIFY(controller.externalReloadBannerVisible());
        rawlab::DarkroomState diskCheck{};
        QVERIFY(bridge.loadPhotoEdit(photoA, catalog, diskCheck, nullptr, true));
        QVERIFY2(std::abs(diskCheck.params.exposureEv - (-0.9f)) < 0.01f,
                 "Slider tweak during unresolved conflict banner must not clobber external disk edit");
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

        // Part D: Async save + concurrent newer local edit must preserve newer edit on flush.
        controller.setAutoSaveTimerEnabled(true);
        controller.setExposureEv(0.35, false);
        QVERIFY(controller.drainPendingSaves(5000));
        controller.setExposureEv(1.15, false);
        QCoreApplication::processEvents();
        QVERIFY(controller.flushPendingSave());

        rawlab::EditStoreBridge verifyBridge;
        verifyBridge.setDataDir(testDataDir_->path());
        rawlab::CatalogRepository catalog;
        rawlab::DarkroomState persisted{};
        QVERIFY(verifyBridge.loadPhotoEdit(rawPath, catalog, persisted, nullptr, true));
        QVERIFY2(std::abs(persisted.params.exposureEv - 1.15f) < 0.01f,
                 "Newer edit made while async save completion was queued must not be lost");
    }

    // 自己的保存已经写完、结果还排在界面线程的事件队列里时检查磁盘。
    // drainPendingSaves 只等保存线程，不处理事件，每次都正好停在这个时刻。
    void ownSaveIsNotTakenForAnExternalEdit() {
        QTemporaryDir photoDir;
        QVERIFY(photoDir.isValid());
        const QString photo = photoDir.filePath(QStringLiteral("own_save.png"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), photo));
        rawlab::DevelopController controller;
        controller.setGpuMode(SONY2FUJI_GPU_OFF);
        controller.setPreviewLongEdge(256);
        controller.openFile(photo);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        QSignalSpy banner(&controller, &rawlab::DevelopController::externalReloadChanged);
        rawlab::EditStoreBridge disk;
        disk.setDataDir(testDataDir_->path());
        const auto storedEv = [&] {
            rawlab::CatalogRepository catalog;
            rawlab::DarkroomState state{};
            return disk.loadPhotoEdit(photo, catalog, state, nullptr, true) ? static_cast<double>(state.params.exposureEv) : 0.0;
        };
        const auto saveWithoutNoting = [&](double ev) {
            controller.setExposureEv(ev, false);
            return controller.drainPendingSaves(5000) && storedEv() == static_cast<double>(static_cast<float>(ev));
        };

        // 保存之后没有新改动、又改了一次、连着两次保存都没登记，三种时刻都不提示。
        QVERIFY(saveWithoutNoting(0.25));
        controller.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QCOMPARE(banner.count(), 0);
        QVERIFY(saveWithoutNoting(0.5));
        controller.setExposureEv(0.75, false);
        controller.checkExternalStoreNow();
        QCOMPARE(banner.count(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(storedEv(), 0.75, 5000);  // 自动保存照常继续
        QVERIFY(saveWithoutNoting(1.0));
        QVERIFY(saveWithoutNoting(1.25));
        controller.checkExternalStoreNow();
        QTest::qWait(600);  // 再过一次 450 毫秒的定时检查
        QCOMPARE(banner.count(), 0);
        QCOMPARE(controller.exposureEv(), 1.25);

        // 同一时刻别的程序真的改了：没有新改动就直接换成它的。
        QVERIFY(saveWithoutNoting(1.5));
        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), photo, -0.5));
        controller.checkExternalStoreNow();
        QTRY_COMPARE_WITH_TIMEOUT(controller.exposureEv(), -0.5, 5000);
        QCOMPARE(banner.count(), 0);

        // 有新改动就提示，两边都不覆盖。
        QVERIFY(saveWithoutNoting(1.75));
        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), photo, -0.75));
        controller.setExposureEv(2.0, false);
        controller.checkExternalStoreNow();
        QTRY_VERIFY_WITH_TIMEOUT(controller.externalReloadBannerVisible(), 5000);
        QTest::qWait(400);
        QCOMPARE(controller.exposureEv(), 2.0);
        QCOMPARE(storedEv(), -0.75);
    }

    // 存盘只留四位小数的数值：存下来的和编辑里的差一点尾数，不能因此当成别的程序改的。
    void ownRoundedSaveIsNotTakenForAnExternalEdit_data() {
        QTest::addColumn<int>("setting");
        const char* names[] = {"colour wheel", "hsl", "parametric curve", "sharpening radius", "sharpening threshold", "corner boost"};
        for (int i = 0; i < 6; ++i) QTest::newRow(names[i]) << i;
    }

    void ownRoundedSaveIsNotTakenForAnExternalEdit() {
        QFETCH(int, setting);
        QTemporaryDir photoDir;
        const QString photo = photoDir.filePath(QStringLiteral("rounded.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photo));
        rawlab::DevelopController c;
        c.setGpuMode(SONY2FUJI_GPU_OFF);
        c.setPreviewLongEdge(256);
        c.openFile(photo);
        QTRY_VERIFY_WITH_TIMEOUT(c.settledEpoch() > 0u, 15000);
        QSignalSpy banner(&c, &rawlab::DevelopController::externalReloadChanged);

        c.setExposureEv(0.5, false);
        switch (setting) {
            case 0: c.setGradingWheel(1, 58.240512, 75.994433, false); break;
            case 1: c.setHslValue(0, 0, 33.333333, false); break;
            case 2: c.setParametricLights(33.333333, false); break;
            case 3: c.setCaptureSharpeningRadius(0.73333333, false); break;
            case 4: c.setCaptureSharpeningThreshold(33.33333, false); break;
            default: c.setCaptureSharpeningCornerBoost(0.33333333, false); break;
        }
        const int steps = c.undoCount();
        QVERIFY(steps >= 2);
        QVERIFY(c.drainPendingSaves(5000));
        c.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QCOMPARE(c.undoCount(), steps);  // 当成外部编辑的话，撤销历史会被清空

        QVERIFY(c.drainPendingSaves(5000));
        c.setExposureEv(0.75, false);
        c.checkExternalStoreNow();
        QCOMPARE(banner.count(), 0);
        QVERIFY(c.drainPendingSaves(5000));
        c.setExposureEv(1.0, false);
        c.checkExternalStoreNow();
        QCoreApplication::processEvents();  // 上一次保存登记时，手里已有新的改动
        QCOMPARE(banner.count(), 0);

        QVERIFY(writeNativeExposureEdit(testDataDir_->path(), photo, -0.5));
        c.checkExternalStoreNow();
        QTRY_VERIFY_WITH_TIMEOUT(c.externalReloadBannerVisible(), 5000);
        QCOMPARE(c.exposureEv(), 1.0);
    }

    // 外部只改 Linux 不展示但需原样带走的字段（HDR、未知设置、wrapper/state/unknown_slices、胶片/柔焦未知项）时，
    // Linux 下次保存不能把它们覆盖回旧值，重置也不能把外部记录删掉。
    void externalCarriedOnlyChangesSurviveNextSave() {
        QTemporaryDir photoDir;
        QVERIFY(photoDir.isValid());
        const QString photo = photoDir.filePath(QStringLiteral("carried.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photo));
        const QString canon = rawlab::WorkspaceFolderModel::canonicalizePath(photo);

        const auto readRawRecord = [&](const QString& target) -> QJsonObject {
            sony2fuji_store* store = nullptr;
            if (sony2fuji_store_open(testDataDir_->path().toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK || !store) {
                return {};
            }
            int32_t found = 0;
            sony2fuji_blob blob{};
            const QString key = rawlab::WorkspaceFolderModel::canonicalizePath(target);
            (void)sony2fuji_edits_get(store, key.toUtf8().constData(), 0, &found, &blob);
            QJsonObject obj;
            if (found != 0 && blob.data != nullptr && blob.size_bytes > 0) {
                obj = QJsonDocument::fromJson(QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))).object();
            }
            sony2fuji_release_blob(&blob);
            sony2fuji_store_close(store);
            return obj;
        };

        const auto writeCarried = [&](const QString& target, double ev, double hdrEv, const QString& tag, bool withAnalog) -> bool {
            sony2fuji_store* store = nullptr;
            if (sony2fuji_store_open(testDataDir_->path().toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK || !store) {
                return false;
            }
            const QString key = rawlab::WorkspaceFolderModel::canonicalizePath(target);
            QJsonObject settings;
            settings.insert(QStringLiteral("exposure"), ev);
            settings.insert(QStringLiteral("hdr"), QJsonObject{
                {QStringLiteral("mode"), QStringLiteral("sdr")},
                {QStringLiteral("exposure"), hdrEv},
                {QStringLiteral("contrast"), 0.42},
            });
            settings.insert(QStringLiteral("extFutureSetting"), tag);
            if (withAnalog) {
                settings.insert(QStringLiteral("opticalDiffusion"), QJsonObject{
                    {QStringLiteral("enabled"), true},
                    {QStringLiteral("family"), QStringLiteral("Shadow-Retaining Mist")},
                    {QStringLiteral("preset"), QStringLiteral("Light 1/4")},
                    {QStringLiteral("intensity"), 0.6},
                    {QStringLiteral("extDiffField"), tag},
                    {QStringLiteral("highlight_recovery"), QJsonObject{
                        {QStringLiteral("enabled"), false},
                        {QStringLiteral("extRecField"), tag},
                    }},
                });
                settings.insert(QStringLiteral("filmEmulsion"), QJsonObject{
                    {QStringLiteral("enabled"), true},
                    {QStringLiteral("stock"), QStringLiteral("Portra 160")},
                    {QStringLiteral("strength"), 0.7},
                    {QStringLiteral("extFilmField"), tag},
                    {QStringLiteral("halation"), QJsonObject{
                        {QStringLiteral("enabled"), false},
                        {QStringLiteral("extHalField"), tag},
                    }},
                });
            }
            QJsonObject state;
            state.insert(QStringLiteral("settings"), settings);
            state.insert(QStringLiteral("extStateCarry"), tag);
            QJsonObject record;
            record.insert(QStringLiteral("identity"), buildPosixIdentity(key));
            record.insert(QStringLiteral("state"), state);
            record.insert(QStringLiteral("extWrapperCarry"), tag);
            record.insert(QStringLiteral("unknown_slices"), QJsonObject{{QStringLiteral("extSliceCarry"), tag}});
            const QByteArray payload = QJsonDocument(record).toJson(QJsonDocument::Compact);
            const sony2fuji_status st = sony2fuji_edits_upsert(store, key.toUtf8().constData(), payload.constData());
            sony2fuji_store_close(store);
            return st == SONY2FUJI_STATUS_OK;
        };

        const auto verifyCarried = [&](const QJsonObject& rec, double expectedEv, double expectedHdrEv, const QString& expectedTag, bool withAnalog, bool isNativeDb) {
            const QJsonObject st = rec.value(QStringLiteral("state")).toObject();
            const QJsonObject set = st.value(QStringLiteral("settings")).toObject();
            QVERIFY(std::abs(set.value(QStringLiteral("exposure")).toDouble() - expectedEv) < 0.01);
            QVERIFY2(std::abs(set.value(QStringLiteral("hdr")).toObject().value(QStringLiteral("exposure")).toDouble() - expectedHdrEv) < 0.01,
                     qPrintable(QStringLiteral("hdr.exposure mismatch: %1").arg(QString::fromUtf8(QJsonDocument(rec).toJson(QJsonDocument::Compact)))));
            QCOMPARE(set.value(QStringLiteral("extFutureSetting")).toString(), expectedTag);
            if (isNativeDb) {
                const QJsonObject unk = rec.value(QStringLiteral("unknown_slices")).toObject();
                QCOMPARE(unk.value(QStringLiteral("extSliceCarry")).toString(), expectedTag);
                QCOMPARE(unk.value(QStringLiteral("record")).toObject().value(QStringLiteral("extStateCarry")).toString(), expectedTag);
                QCOMPARE(unk.value(QStringLiteral("record_extWrapperCarry")).toString(), expectedTag);
            } else {
                QCOMPARE(st.value(QStringLiteral("extStateCarry")).toString(), expectedTag);
                QCOMPARE(rec.value(QStringLiteral("extWrapperCarry")).toString(), expectedTag);
            }
            if (withAnalog) {
                const QJsonObject diff = set.value(QStringLiteral("opticalDiffusion")).toObject();
                QCOMPARE(diff.value(QStringLiteral("extDiffField")).toString(), expectedTag);
                QCOMPARE(diff.value(QStringLiteral("highlight_recovery")).toObject().value(QStringLiteral("extRecField")).toString(), expectedTag);
                const QJsonObject film = set.value(QStringLiteral("filmEmulsion")).toObject();
                QCOMPARE(film.value(QStringLiteral("extFilmField")).toString(), expectedTag);
                QCOMPARE(film.value(QStringLiteral("halation")).toObject().value(QStringLiteral("extHalField")).toString(), expectedTag);
            }
        };

        // 场景 A：编辑器干净无未保存改动，外部只改透传字段，Linux 随后做 SDR 调整并保存。
        QVERIFY(writeCarried(photo, 0.25, 1.0, QStringLiteral("v1"), true));
        rawlab::DevelopController controller;
        controller.setGpuMode(SONY2FUJI_GPU_OFF);
        controller.setPreviewLongEdge(256);
        controller.setAutoSaveTimerEnabled(false);
        controller.openFile(photo);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        QVERIFY(std::abs(controller.exposureEv() - 0.25) < 0.01);

        QVERIFY(writeCarried(photo, 0.25, 2.75, QStringLiteral("v2"), true));
        controller.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QVERIFY(!controller.externalReloadBannerVisible());

        controller.setExposureEv(0.85, false);
        QVERIFY(controller.flushPendingSave());
        verifyCarried(readRawRecord(photo), 0.85, 2.75, QStringLiteral("v2"), true, true);
        QFile mirrorFile(QDir(testDataDir_->path()).filePath(QStringLiteral("Edits/edits.json")));
        QVERIFY(mirrorFile.open(QIODevice::ReadOnly));
        const QJsonObject mirrorRec = QJsonDocument::fromJson(mirrorFile.readAll()).object()
            .value(QStringLiteral("records")).toObject().value(canon).toObject();
        verifyCarried(mirrorRec, 0.85, 2.75, QStringLiteral("v2"), true, false);

        // 场景 B：有本地未保存草稿时，外部只改透传字段不弹冲突条，本地保存同样带走新透传字段。
        controller.setExposureEv(1.35, false);
        QVERIFY(writeCarried(photo, 0.85, 3.5, QStringLiteral("v3"), true));
        controller.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QVERIFY(!controller.externalReloadBannerVisible());
        QVERIFY(std::abs(controller.exposureEv() - 1.35) < 0.01);
        QVERIFY(controller.flushPendingSave());
        verifyCarried(readRawRecord(photo), 1.35, 3.5, QStringLiteral("v3"), true, true);

        // 场景 C：原本无记录的中性照片，外部新增仅含透传字段的记录后，本地编辑再重置不能把外部记录删掉。
        const QString neutralPhoto = photoDir.filePath(QStringLiteral("carried_neutral.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), neutralPhoto));
        controller.openFile(neutralPhoto);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        QVERIFY(writeCarried(neutralPhoto, 0.0, 1.5, QStringLiteral("keep"), false));
        controller.checkExternalStoreNow();
        QCoreApplication::processEvents();
        controller.setExposureEv(0.5, false);
        controller.resetAdjustments();
        QVERIFY(controller.flushPendingSave());
        verifyCarried(readRawRecord(neutralPhoto), 0.0, 1.5, QStringLiteral("keep"), false, true);

        // 场景 D：有未保存草稿且外部同时改了曝光与 HDR 弹出冲突提示条：
        // (1) 点“保留本地”，(2) 不作回答直接切到下一张照片；两次都必须保留本地曝光与外部 HDR 透传字段。
        controller.openFile(photo);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        controller.setExposureEv(1.4, false);
        QVERIFY(writeCarried(photo, 0.1, 4.25, QStringLiteral("v4"), true));
        controller.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QVERIFY(controller.externalReloadBannerVisible());
        controller.keepLocalDraftOverExternal();
        verifyCarried(readRawRecord(photo), 1.4, 4.25, QStringLiteral("v4"), true, true);

        controller.setExposureEv(1.9, false);
        QVERIFY(writeCarried(photo, 0.2, 5.0, QStringLiteral("v5"), true));
        controller.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QVERIFY(controller.externalReloadBannerVisible());
        controller.openFile(neutralPhoto);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        verifyCarried(readRawRecord(photo), 1.9, 5.0, QStringLiteral("v5"), true, true);

        // 场景 E（第 11 项）：冲突条打开时先导出（不作答），再点“采用外部”：画面与磁盘都必须回到外部值 0.75，重开仍为 0.75；
        // 若磁盘本来就已经是外部值（未导出/重置），点“采用外部”不应多余写盘。
        controller.openFile(photo);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        controller.setExposureEv(1.0, false);
        QVERIFY(writeCarried(photo, 0.75, 5.25, QStringLiteral("v6"), true));
        controller.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QVERIFY(controller.externalReloadBannerVisible());

        const QString outJpg = photoDir.filePath(QStringLiteral("conflict-export.jpg"));
        controller.startExport(outJpg, 0, 0, 90, 0, 0, 0, false, false);
        QTRY_VERIFY_WITH_TIMEOUT(!controller.exporting(), 15000);
        QVERIFY(QFileInfo::exists(outJpg));
        QVERIFY(std::abs(readRawRecord(photo).value(QStringLiteral("state")).toObject()
                             .value(QStringLiteral("settings")).toObject()
                             .value(QStringLiteral("exposure")).toDouble() - 1.0) < 0.01);

        controller.acceptExternalReload();
        QVERIFY(std::abs(controller.exposureEv() - 0.75) < 0.01);
        verifyCarried(readRawRecord(photo), 0.75, 5.25, QStringLiteral("v6"), true, true);

        // 正常场景（无中途导出）：磁盘已是外部值，点“采用外部”不触发多余写盘。
        controller.setExposureEv(1.2, false);
        QVERIFY(writeCarried(photo, 0.6, 5.5, QStringLiteral("v7"), true));
        controller.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QVERIFY(controller.externalReloadBannerVisible());
        const uint64_t seqBefore = readEditsNotifySeq(testDataDir_->path());
        controller.acceptExternalReload();
        QVERIFY(std::abs(controller.exposureEv() - 0.6) < 0.01);
        QCOMPARE(readEditsNotifySeq(testDataDir_->path()), seqBefore);
    }

private:
    std::unique_ptr<QTemporaryDir> testDataDir_;
};

int main(int argc, char* argv[]) {
    if (argc >= 2 && std::strcmp(argv[1], "--wal-worker") == 0) {
        return runWalWorkerMode(argc, argv);
    }
    QGuiApplication app(argc, argv);
    WorkspaceHotReloadTests tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "workspace_hotreload_tests.moc"
