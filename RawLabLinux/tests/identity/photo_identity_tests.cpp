#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/Store/PhotoIdentityController.h"
#include "Bridge/Store/SharedEditStore.h"
#include "Workspace/ExternalStoreWatcher.h"
#include "Workspace/PhotoFileIdentity.h"
#include "Workspace/PhotoMarkStore.h"
#include "Workspace/ThumbnailCache.h"
#include "Workspace/WorkspaceFolderModel.h"
#include "../agent/agent_rpc_client.h"
#include "sony2fuji_c.h"
#include "sony2fuji_photo_identity.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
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
#include <ctime>
#include <sys/stat.h>
#include <utime.h>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

// 合成互相内容不同但尺寸可控的小 PNG（不用私人照片）。
QString createSynthPng(const QString& path, int seed, int w = 48, int h = 36) {
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int r = (x * 7 + y * 3 + seed * 37) & 0xFF;
            const int g = (x * 5 + y * 11 + seed * 73) & 0xFF;
            const int b = (x * 13 + y * 2 + seed * 19) & 0xFF;
            img.setPixelColor(x, y, QColor(r, g, b));
        }
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    return img.save(path, "PNG") ? path : QString();
}

// 修改文件 mtime（向前移 2 小时），不动文件内容。
bool shiftFileMtime(const QString& path, time_t deltaSeconds) {
    struct stat st{};
    const QByteArray utf8 = path.toUtf8();
    if (::stat(utf8.constData(), &st) != 0) return false;
    struct utimbuf tb{};
    tb.actime = st.st_atime + deltaSeconds;
    tb.modtime = st.st_mtime + deltaSeconds;
    return ::utime(utf8.constData(), &tb) == 0;
}

rawlab::BackfillOptions fastBackfillOpts() {
    rawlab::BackfillOptions opts{};
    opts.initialDelayMs = 15;
    opts.stepIntervalMs = 10;
    opts.writeDebounceMs = 30;
    opts.maxItemsPerStep = 16u;
    return opts;
}

void initController(rawlab::DevelopController& ctrl, const QString& dataDir) {
    ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
    ctrl.setPreviewLongEdge(128);
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.photoIdentity()->configureBackfillForTesting(fastBackfillOpts());
    ctrl.setDataDir(dataDir);
}

QStringList listSnapshotNames(const QString& dataDir, const QString& photoPath) {
    const auto store = rawlab::SharedEditStore::acquire(dataDir);
    if (!store || !store->isOpen()) return {};
    const QString canon = rawlab::WorkspaceFolderModel::canonicalizePath(photoPath);
    sony2fuji_blob blob{};
    QStringList names;
    if (sony2fuji_edits_snapshots_list(store->rawHandle(), canon.toUtf8().constData(), "sdr", &blob) == SONY2FUJI_STATUS_OK &&
        blob.data != nullptr && blob.size_bytes > 0u) {
        const QJsonObject obj = QJsonDocument::fromJson(
            QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
        ).object();
        for (const QJsonValue& item : obj.value(QStringLiteral("snapshots")).toArray()) {
            names.push_back(item.toObject().value(QStringLiteral("name")).toString());
        }
    }
    sony2fuji_release_blob(&blob);
    return names;
}

bool createNamedSnapshotViaBridge(const QString& dataDir, const QString& photoPath, const rawlab::DarkroomState& state, const QString& name) {
    rawlab::EditStoreBridge bridge;
    bridge.setDataDir(dataDir);
    rawlab::EditSnapshotSummary summary{};
    return bridge.ensurePreAgentBaselineSnapshot(photoPath, state, true, name, summary);
}

bool folderPhotoIsEdited(const rawlab::DevelopController& ctrl, const QString& fileName) {
    for (const QVariant& item : ctrl.folderPhotos()) {
        const QVariantMap row = item.toMap();
        if (row.value(QStringLiteral("name")).toString() == fileName) {
            return row.value(QStringLiteral("isEdited")).toBool();
        }
    }
    return false;
}

QString discoverSony2FujiCli() {
    const QString buildDir = QStringLiteral(RAWLAB_LUTOOLS_BUILD_DIR);
    for (const QString& rel : {QStringLiteral("bin/sony2fuji"), QStringLiteral("sony2fuji")}) {
        const QString cand = QDir(buildDir).filePath(rel);
        if (QFileInfo(cand).isExecutable()) {
            return cand;
        }
    }
    return {};
}

bool runCliSyncExposure(const QString& cliBin, const QString& dataDir, const QString& photoPath, double exposureEv, const QString& tmpDir) {
    const QString reqPath = QDir(tmpDir).filePath(QStringLiteral("cli_sync_req_%1.json").arg(QFileInfo(photoPath).baseName()));
    QJsonObject req;
    req.insert(QStringLiteral("data_dir"), dataDir);
    req.insert(QStringLiteral("photo_path"), rawlab::WorkspaceFolderModel::canonicalizePath(photoPath));
    req.insert(QStringLiteral("is_raster"), true);
    req.insert(QStringLiteral("auto_snapshot"), false);
    req.insert(QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("exposure"), exposureEv}});
    QFile f(reqPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(QJsonDocument(req).toJson(QJsonDocument::Compact));
    f.close();

    QProcess proc;
    proc.start(cliBin, {QStringLiteral("--json"), QStringLiteral("--sync-photo-edit"), QStringLiteral("--request"), reqPath});
    return proc.waitForFinished(15000) && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
}

}  // namespace

class PhotoIdentityTests : public QObject {
    Q_OBJECT

private slots:
    // 测试 1：改名、移动、复制、文件夹整体改名、只改修改时间（不手工调补算）。
    void test1_followAcrossRenameMoveCopyFolderRenameAndTouch() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString dirA = tempDir.filePath(QStringLiteral("folderA"));
        const QString dirB = tempDir.filePath(QStringLiteral("folderB"));
        QVERIFY(QDir().mkpath(dirA) && QDir().mkpath(dirB));

        const QString pRename = createSynthPng(QDir(dirA).filePath(QStringLiteral("orig_rename.png")), 11);
        const QString pMove = createSynthPng(QDir(dirA).filePath(QStringLiteral("orig_move.png")), 22);
        const QString pCopy = createSynthPng(QDir(dirA).filePath(QStringLiteral("orig_copy.png")), 33);
        const QString pTouch = createSynthPng(QDir(dirA).filePath(QStringLiteral("orig_touch.png")), 44);
        const QString dirC = tempDir.filePath(QStringLiteral("folderC"));
        QVERIFY(QDir().mkpath(dirC));
        const QString pDirPhoto = createSynthPng(QDir(dirC).filePath(QStringLiteral("in_dir.png")), 55);
        QVERIFY(!pRename.isEmpty() && !pMove.isEmpty() && !pCopy.isEmpty() && !pTouch.isEmpty() && !pDirPhoto.isEmpty());

        // 第一轮控制器：调整、建命名快照、设星级/留用/颜色标签、保存，等待后台自动补算完成（不手工调 backfill_step）。
        {
            rawlab::DevelopController c1;
            initController(c1, dataDir);
            const QList<QPair<QString, double>> items = {
                {pRename, 0.75}, {pMove, -0.55}, {pCopy, 1.10}, {pTouch, 0.45}, {pDirPhoto, -0.85}
            };
            for (const auto& [path, ev] : items) {
                c1.openFile(path);
                c1.setExposureEv(ev, false);
                QVERIFY(c1.flushPendingSave());
                QVERIFY(createNamedSnapshotViaBridge(dataDir, path, c1.darkroomState(), QStringLiteral("KeepSnap")));
                QVERIFY(c1.workflow()->setRating(4, false));
                QVERIFY(c1.workflow()->togglePickFlag(false));
                QVERIFY(c1.workflow()->toggleColorLabel(QStringLiteral("green"), false));
            }
            // 等后台防抖自动补算跑完本轮。
            QTRY_VERIFY_WITH_TIMEOUT(!c1.photoIdentity()->isBackfillActive(), 8000);
            QVERIFY(c1.photoIdentity()->waitForBackfillIdle(5000));
            QVERIFY(c1.worker().waitForIdle(5000));
        }

        // 文件系统操作：改名、移到别的文件夹、复制副本、改修改时间、整夹改名。
        const QString renamedPath = QDir(dirA).filePath(QStringLiteral("after_rename.png"));
        QVERIFY(QFile::rename(pRename, renamedPath));
        const QString movedPath = QDir(dirB).filePath(QStringLiteral("moved_here.png"));
        QVERIFY(QFile::rename(pMove, movedPath));
        const QString copiedPath = QDir(dirB).filePath(QStringLiteral("copied_here.png"));
        QVERIFY(QFile::copy(pCopy, copiedPath));
        QVERIFY(shiftFileMtime(pTouch, -7200));
        const QString dirCRenamed = tempDir.filePath(QStringLiteral("folderC_renamed"));
        QVERIFY(QDir().rename(dirC, dirCRenamed));
        const QString dirPhotoAfter = QDir(dirCRenamed).filePath(QStringLiteral("in_dir.png"));

        // 换一个全新的控制器（相当于重启应用）验证：文件夹后台扫描标“已编辑”，打开后调整、快照、星级/留用/颜色标签都在。
        rawlab::DevelopController c2;
        initController(c2, dataDir);

        auto verifyFollowed = [&](const QString& folder, const QString& path, const QString& fileName, double expectedEv) {
            c2.openDirectory(folder);
            QVERIFY(c2.photoIdentity()->waitForFolderCandidateScan(5000));
            QCoreApplication::processEvents();
            QTRY_VERIFY_WITH_TIMEOUT(folderPhotoIsEdited(c2, fileName), 5000);
            c2.openFile(path);
            QVERIFY2(std::abs(c2.exposureEv() - expectedEv) < 1e-3,
                     qPrintable(QStringLiteral("%1 ev=%2 expected=%3").arg(fileName).arg(c2.exposureEv()).arg(expectedEv)));
            QVERIFY(listSnapshotNames(dataDir, path).contains(QStringLiteral("KeepSnap")));
            QVERIFY2(c2.workflow()->currentPhotoRating() == 4,
                     qPrintable(QStringLiteral("%1 rating=%2 pick=%3 color=%4 expected=4")
                                    .arg(fileName)
                                    .arg(c2.workflow()->currentPhotoRating())
                                    .arg(c2.workflow()->currentPhotoPickFlag())
                                    .arg(c2.workflow()->currentPhotoColorLabel())));
            QCOMPARE(c2.workflow()->currentPhotoPickFlag(), 1);
            QCOMPARE(c2.workflow()->currentPhotoColorLabel(), QStringLiteral("green"));
        };

        verifyFollowed(dirA, renamedPath, QStringLiteral("after_rename.png"), 0.75);
        verifyFollowed(dirA, pTouch, QStringLiteral("orig_touch.png"), 0.45);
        verifyFollowed(dirB, movedPath, QStringLiteral("moved_here.png"), -0.55);
        verifyFollowed(dirB, copiedPath, QStringLiteral("copied_here.png"), 1.10);
        verifyFollowed(dirCRenamed, dirPhotoAfter, QStringLiteral("in_dir.png"), -0.85);
        QVERIFY(c2.worker().waitForIdle(5000));
    }

    // 测试 2：副本独立编辑、重置后移动不复活、目标已有星级不被覆盖。
    void test2_copiesIndependentResetDoesNotResurrectAndExistingMarksPreserved() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString photosDir = tempDir.filePath(QStringLiteral("photos"));
        const QString dstDir = tempDir.filePath(QStringLiteral("dst"));
        QVERIFY(QDir().mkpath(photosDir) && QDir().mkpath(dstDir));

        const QString orig = createSynthPng(QDir(photosDir).filePath(QStringLiteral("orig.png")), 61);
        const QString resetSrc = createSynthPng(QDir(photosDir).filePath(QStringLiteral("reset_src.png")), 62);
        const QString markSrc = createSynthPng(QDir(photosDir).filePath(QStringLiteral("mark_src.png")), 63);
        const QString markDst = QDir(dstDir).filePath(QStringLiteral("mark_dst.png"));

        {
            rawlab::DevelopController c1;
            initController(c1, dataDir);
            c1.openFile(orig);
            c1.setExposureEv(0.90, false);
            QVERIFY(c1.flushPendingSave());

            c1.openFile(resetSrc);
            c1.setExposureEv(1.20, false);
            QVERIFY(c1.flushPendingSave());
            QTRY_VERIFY_WITH_TIMEOUT(!c1.photoIdentity()->isBackfillActive(), 8000);
            c1.resetAdjustments();
            QVERIFY(c1.flushPendingSave());

            c1.openFile(markSrc);
            c1.setExposureEv(0.60, false);
            QVERIFY(c1.flushPendingSave());
            QVERIFY(c1.workflow()->setRating(5, false));

            QTRY_VERIFY_WITH_TIMEOUT(!c1.photoIdentity()->isBackfillActive(), 8000);
            QVERIFY(c1.photoIdentity()->waitForBackfillIdle(5000));
            QVERIFY(c1.worker().waitForIdle(5000));
        }

        // 复制 orig -> copy，并在目标位置提前给 markDst 打 2 星（不应被 5 星盖掉）。
        const QString copyPath = QDir(dstDir).filePath(QStringLiteral("orig_copy.png"));
        QVERIFY(QFile::copy(orig, copyPath));
        const QString resetMoved = QDir(dstDir).filePath(QStringLiteral("reset_moved.png"));
        QVERIFY(QFile::rename(resetSrc, resetMoved));
        QVERIFY(QFile::copy(markSrc, markDst));
        {
            rawlab::PhotoMarkStore marks;
            marks.setDataDir(dataDir);
            QString err;
            const auto saved = marks.update({markDst}, [](rawlab::PhotoCullMetadata& m) { m.rating = 2; }, err);
            QVERIFY(!saved.isEmpty() && err.isEmpty());
        }

        rawlab::DevelopController c2;
        initController(c2, dataDir);

        // 副本先带上 0.90，改为 -0.40 后原片仍是 0.90。
        c2.openFile(copyPath);
        QVERIFY(std::abs(c2.exposureEv() - 0.90) < 1e-3);
        c2.setExposureEv(-0.40, false);
        QVERIFY(c2.flushPendingSave());
        c2.openFile(orig);
        QVERIFY(std::abs(c2.exposureEv() - 0.90) < 1e-3);

        // 重置过的照片移动后不复活旧调整。
        c2.openFile(resetMoved);
        QVERIFY(std::abs(c2.exposureEv() - 0.0) < 1e-3);

        // 目标已有 2 星不被源的 5 星覆盖，但调整 0.60 仍接回。
        c2.openFile(markDst);
        QVERIFY(std::abs(c2.exposureEv() - 0.60) < 1e-3);
        QCOMPARE(c2.workflow()->currentPhotoRating(), 2);
        QVERIFY(c2.worker().waitForIdle(5000));
    }

    // 测试 3 & 4：打开后马上改并保存（含 CLI 写入）；甲开着未改、另一连接给副本存了调整后再保存甲成功。
    void test3And4_immediateEditAfterOpenCliAndSiblingReplicaSave() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString dir = tempDir.filePath(QStringLiteral("photos"));
        QVERIFY(QDir().mkpath(dir));

        const QString pNormal = createSynthPng(QDir(dir).filePath(QStringLiteral("normal.png")), 71);
        const QString pCli = createSynthPng(QDir(dir).filePath(QStringLiteral("cli_photo.png")), 72);
        const QString pA = createSynthPng(QDir(dir).filePath(QStringLiteral("a.png")), 73);
        const QString pB = QDir(dir).filePath(QStringLiteral("b.png"));
        QVERIFY(QFile::copy(pA, pB));

        // 3a: 普通打开后马上修改并保存。
        rawlab::DevelopController ctrl;
        initController(ctrl, dataDir);
        ctrl.openFile(pNormal);
        ctrl.setExposureEv(0.50, false);
        QVERIFY(ctrl.flushPendingSave());

        // 3b: CLI 写入记录后打开，马上改一下再保存成功。
        const QString cliBin = discoverSony2FujiCli();
        if (!cliBin.isEmpty()) {
            QVERIFY(runCliSyncExposure(cliBin, dataDir, pCli, 0.35, tempDir.path()));
            ctrl.openFile(pCli);
            QVERIFY(std::abs(ctrl.exposureEv() - 0.35) < 1e-3);
            ctrl.setExposureEv(0.80, false);
            QVERIFY(ctrl.flushPendingSave());
            rawlab::EditStoreBridge verify;
            verify.setDataDir(dataDir);
            rawlab::DarkroomState st{};
            QVERIFY(verify.loadPhotoEdit(pCli, rawlab::CatalogRepository{}, st, nullptr, true, true));
            QVERIFY(std::abs(st.params.exposureEv - 0.80f) < 1e-3f);
        }

        // 4: 甲开着、没调整过，另一个独立连接给相同副本乙存调整，这时改并保存甲：成功且是用户刚改的值。
        ctrl.openFile(pA);
        QVERIFY(std::abs(ctrl.exposureEv() - 0.0) < 1e-3);
        {
            sony2fuji_store* otherConn = nullptr;
            QCOMPARE(sony2fuji_store_open(dataDir.toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &otherConn), SONY2FUJI_STATUS_OK);
            const rawlab::PosixFileIdentity idB = rawlab::readPosixFileIdentity(pB);
            QJsonObject rec{
                {QStringLiteral("identity"), rawlab::identityToJson(idB)},
                {QStringLiteral("state"), QJsonObject{
                    {QStringLiteral("filmID"), QString()},
                    {QStringLiteral("settings"), QJsonObject{{QStringLiteral("exposure"), -1.25}}}
                }}
            };
            const QByteArray payload = QJsonDocument(rec).toJson(QJsonDocument::Compact);
            QCOMPARE(sony2fuji_edits_upsert(otherConn, idB.path.toUtf8().constData(), payload.constData()), SONY2FUJI_STATUS_OK);
            sony2fuji_store_close(otherConn);
        }
        ctrl.setExposureEv(1.35, false);
        QVERIFY(ctrl.flushPendingSave());

        rawlab::EditStoreBridge check;
        check.setDataDir(dataDir);
        rawlab::DarkroomState savedA{};
        QVERIFY(check.loadPhotoEdit(pA, rawlab::CatalogRepository{}, savedA, nullptr, true, true));
        QVERIFY(std::abs(savedA.params.exposureEv - 1.35f) < 1e-3f);
        QVERIFY(ctrl.worker().waitForIdle(5000));
    }

    // 测试 5：同位置内容变化（单张沿用/不沿用/勾选其余/Esc/换图，以及批量 3 选 2 只问一次 + QML 弹窗）。
    void test5_contentChangedSingleBatchAndQmlDialog() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString dir = tempDir.filePath(QStringLiteral("photos"));
        QVERIFY(QDir().mkpath(dir));
        rawlab::SharedEditStore::setSessionContentChangedDecision(dataDir, std::nullopt);

        const QString p1 = createSynthPng(QDir(dir).filePath(QStringLiteral("c1.png")), 101);
        const QString p2 = createSynthPng(QDir(dir).filePath(QStringLiteral("c2.png")), 102);
        const QString p3 = createSynthPng(QDir(dir).filePath(QStringLiteral("c3.png")), 103);
        const QString p4 = createSynthPng(QDir(dir).filePath(QStringLiteral("c4.png")), 104);
        const QString pBatch1 = createSynthPng(QDir(dir).filePath(QStringLiteral("b1.png")), 105);
        const QString pBatch2 = createSynthPng(QDir(dir).filePath(QStringLiteral("b2.png")), 106);
        const QString pBatch3 = createSynthPng(QDir(dir).filePath(QStringLiteral("b3.png")), 107);

        {
            rawlab::DevelopController c1;
            initController(c1, dataDir);
            for (const QString& p : {p1, p2, p3, p4, pBatch1, pBatch2, pBatch3}) {
                c1.openFile(p);
                c1.setExposureEv(0.70, false);
                QVERIFY(c1.flushPendingSave());
            }
            QTRY_VERIFY_WITH_TIMEOUT(!c1.photoIdentity()->isBackfillActive(), 8000);
            QVERIFY(c1.photoIdentity()->waitForBackfillIdle(5000));
            QVERIFY(c1.worker().waitForIdle(5000));
        }

        // 把 p1..p4、pBatch1、pBatch2 替换成不同内容与不同尺寸（保证非 exact 且内容变了）；pBatch3 不动。
        QVERIFY(!createSynthPng(p1, 201, 56, 40).isEmpty());
        QVERIFY(!createSynthPng(p2, 202, 56, 40).isEmpty());
        QVERIFY(!createSynthPng(p3, 203, 56, 40).isEmpty());
        QVERIFY(!createSynthPng(p4, 204, 56, 40).isEmpty());
        QVERIFY(!createSynthPng(pBatch1, 205, 56, 40).isEmpty());
        QVERIFY(!createSynthPng(pBatch2, 206, 56, 40).isEmpty());

        rawlab::DevelopController c2;
        initController(c2, dataDir);

        // 5a: Esc 取消 -> 旧记录不动，下次再问；等待期间按没有调整显示且不能改、不会保存。
        c2.openFile(p1);
        QVERIFY(c2.photoIdentity()->decisionDialogOpen());
        QVERIFY(!c2.photoIdentity()->decisionDialogBatch());
        QVERIFY(std::abs(c2.exposureEv() - 0.0) < 1e-3);
        c2.setExposureEv(2.0, false);
        QVERIFY(std::abs(c2.exposureEv() - 0.0) < 1e-3);  // 弹窗开着不能改
        c2.photoIdentity()->dismissDecisionDialog();
        QVERIFY(!c2.photoIdentity()->decisionDialogOpen());

        // 5b: 再开 p1 仍会问；期间换到 pBatch3 时弹窗自动关掉且 p1 旧记录不动。
        c2.openFile(p1);
        QVERIFY(c2.photoIdentity()->decisionDialogOpen());
        c2.openFile(pBatch3);
        QVERIFY(!c2.photoIdentity()->decisionDialogOpen());
        QVERIFY(std::abs(c2.exposureEv() - 0.70) < 1e-3);

        // 5c: 再开 p1 并选“沿用” -> 载入 0.70 且不算一次修改（canUndo == false）。
        c2.openFile(p1);
        QVERIFY(c2.photoIdentity()->decisionDialogOpen());
        c2.photoIdentity()->keepPreviousAdjustments(false);
        QVERIFY(!c2.photoIdentity()->decisionDialogOpen());
        QVERIFY(std::abs(c2.exposureEv() - 0.70) < 1e-3);
        QVERIFY(!c2.canUndo());

        // 5d: 开 p2 并选“不沿用” -> 保持中性，再查一次不再要求决定（needsDecision == false）。
        c2.openFile(p2);
        QVERIFY(c2.photoIdentity()->decisionDialogOpen());
        c2.photoIdentity()->discardPreviousAdjustments(false);
        QVERIFY(!c2.photoIdentity()->decisionDialogOpen());
        QVERIFY(std::abs(c2.exposureEv() - 0.0) < 1e-3);
        {
            rawlab::EditStoreBridge probe;
            probe.setDataDir(dataDir);
            rawlab::PhotoIdentityResolutionInfo res{};
            QVERIFY(probe.resolvePhotoIdentityOnly(p2, true, res));
            QVERIFY(!res.needsDecision());
            QVERIFY(!res.found);
        }

        // 5e: 批量 3 张（pBatch1, pBatch2 变了，pBatch3 没变）批量导出：只问一次（count == 2）。
        QTemporaryDir exportOut;
        QVERIFY(exportOut.isValid());
        c2.openDirectory(dir);
        c2.openFile(p1);  // 当前开着 p1，选中 3 张批量目标
        c2.workflow()->clearSelection();
        c2.workflow()->togglePhotoSelected(pBatch1);
        c2.workflow()->togglePhotoSelected(pBatch2);
        c2.workflow()->togglePhotoSelected(pBatch3);
        QSignalSpy batchDialogSpy(c2.photoIdentity(), &rawlab::PhotoIdentityController::decisionDialogChanged);
        QVERIFY(c2.workflow()->startBatchExport(exportOut.path(), QString(), 0, 0, 0, 90, 0, 128, 0, false, false));
        QTRY_VERIFY_WITH_TIMEOUT(c2.photoIdentity()->decisionDialogOpen(), 5000);
        QVERIFY(c2.photoIdentity()->decisionDialogBatch());
        QCOMPARE(c2.photoIdentity()->decisionBatchCount(), 2);
        c2.photoIdentity()->keepPreviousAdjustments(false);
        QVERIFY(c2.workflow()->waitForBatchExportFinished(30000));
        QCOMPARE(c2.workflow()->batchExportSucceeded(), 3);
        QCOMPARE(c2.workflow()->batchExportFailed(), 0);

        // 5e-2: 批量同步（3 张目标里 2 张变了，1 张没变）：同样只问一次（count == 2）。
        QVERIFY(!createSynthPng(pBatch1, 305, 60, 44).isEmpty());
        QVERIFY(!createSynthPng(pBatch2, 306, 60, 44).isEmpty());
        c2.openFile(p1);
        c2.setExposureEv(1.40, false);
        QVERIFY(c2.flushPendingSave());
        c2.workflow()->clearSelection();
        c2.workflow()->togglePhotoSelected(pBatch1);
        c2.workflow()->togglePhotoSelected(pBatch2);
        c2.workflow()->togglePhotoSelected(pBatch3);
        (void)c2.workflow()->syncCurrentToSelectedPhotos(c2.workflow()->defaultCopyScope());
        QTRY_VERIFY_WITH_TIMEOUT(c2.photoIdentity()->decisionDialogOpen(), 5000);
        QVERIFY(c2.photoIdentity()->decisionDialogBatch());
        QCOMPARE(c2.photoIdentity()->decisionBatchCount(), 2);
        c2.photoIdentity()->discardPreviousAdjustments(false);
        QVERIFY(c2.workflow()->waitForPendingBatchTransfer(10000));
        {
            rawlab::EditStoreBridge syncCheck;
            syncCheck.setDataDir(dataDir);
            rawlab::DarkroomState stSync{};
            QVERIFY(syncCheck.loadPhotoEdit(pBatch1, rawlab::CatalogRepository{}, stSync, nullptr, true, true));
            QVERIFY(std::abs(stSync.params.exposureEv - 1.40f) < 1e-2f);
        }

        // 5f: 勾选“其余照片也这样处理” -> p3 选不沿用并勾选后，打开 p4 不再弹窗。
        c2.openFile(p3);
        QVERIFY(c2.photoIdentity()->decisionDialogOpen());
        c2.photoIdentity()->discardPreviousAdjustments(true);
        QVERIFY(!c2.photoIdentity()->decisionDialogOpen());
        c2.openFile(p4);
        QVERIFY(!c2.photoIdentity()->decisionDialogOpen());
        QVERIFY(std::abs(c2.exposureEv() - 0.0) < 1e-3);

        // 清理会话记住的决断，避免影响后续用例。
        rawlab::SharedEditStore::setSessionContentChangedDecision(dataDir, std::nullopt);
        QVERIFY(c2.worker().waitForIdle(5000));
    }

    // 补充单第 4 条：内容变更弹窗开着时，助手（MCP）修改被拒绝且旧记录逐字节不变；点“沿用”后同一请求成功。
    void testAgentBlockedWhileContentChangedDialogOpen() {
        QTemporaryDir tempDir(QStringLiteral("/tmp/rl-id-agent-XXXXXX"));
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString dir = tempDir.filePath(QStringLiteral("photos"));
        QVERIFY(QDir().mkpath(dir));
        rawlab::SharedEditStore::setSessionContentChangedDecision(dataDir, std::nullopt);

        const QString photo = createSynthPng(QDir(dir).filePath(QStringLiteral("agent_target.png")), 141);
        {
            rawlab::DevelopController c1;
            initController(c1, dataDir);
            c1.openFile(photo);
            c1.setExposureEv(0.70, false);
            QVERIFY(c1.flushPendingSave());
            QTRY_VERIFY_WITH_TIMEOUT(!c1.photoIdentity()->isBackfillActive(), 8000);
            QVERIFY(c1.photoIdentity()->waitForBackfillIdle(5000));
            QVERIFY(c1.worker().waitForIdle(5000));
        }

        // 记录旧编辑库记录原文，随后把同路径照片换成不同内容。
        const QString canon = rawlab::WorkspaceFolderModel::canonicalizePath(photo);
        auto readRawDbBlob = [&]() -> QByteArray {
            sony2fuji_store* s = nullptr;
            if (sony2fuji_store_open(dataDir.toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &s) != SONY2FUJI_STATUS_OK || !s) {
                return {};
            }
            int32_t found = 0;
            sony2fuji_blob b{};
            QByteArray out;
            if (sony2fuji_edits_get(s, canon.toUtf8().constData(), 0, &found, &b) == SONY2FUJI_STATUS_OK && found != 0 && b.data != nullptr) {
                out = QByteArray(static_cast<const char*>(b.data), static_cast<qsizetype>(b.size_bytes));
            }
            sony2fuji_release_blob(&b);
            sony2fuji_store_close(s);
            return out;
        };
        const QByteArray rawBefore = readRawDbBlob();
        QVERIFY(!rawBefore.isEmpty());
        QVERIFY(!createSynthPng(photo, 241, 60, 44).isEmpty());

        rawlab::DevelopController c2;
        initController(c2, dataDir);
        QObject::connect(c2.agent(), &rawlab::AgentController::stateChanged, &c2, [&] {
            if (c2.agent()->confirmationPending()) c2.agent()->allowPendingTakeover();
        });
        QVERIFY(c2.agent()->startIpcServer(tempDir.filePath(QStringLiteral("ipc")), QStringLiteral("win-id-agent")));
        c2.openFile(photo);
        QVERIFY(c2.photoIdentity()->decisionDialogOpen());
        QTRY_VERIFY_WITH_TIMEOUT(c2.settledEpoch() > 0u, 15000);

        const QJsonObject applyParams{
            {QStringLiteral("session_id"), QStringLiteral("s-id")},
            {QStringLiteral("photo"), canon},
            {QStringLiteral("mode"), QStringLiteral("absolute")},
            {QStringLiteral("changes"), QJsonObject{{QStringLiteral("light.exposure"), 1.25}}},
            {QStringLiteral("provenance"), QJsonObject{
                {QStringLiteral("source_kind"), QStringLiteral("agent_mcp")},
                {QStringLiteral("source_note"), QStringLiteral("agent test")}
            }}
        };

        // 询问框开着时：apply_edits 返回 Busy，且旧记录逐字节不变，restoreBeforeAgentEdit 也返回 false。
        const QJsonObject blocked = callRpcPumpingEvents(
            c2.agent()->endpointPath(), c2.agent()->bearerToken(),
            QStringLiteral("apply_edits"), applyParams, 1
        );
        QVERIFY(blocked.contains(QStringLiteral("error")));
        QCOMPARE(blocked.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
                 static_cast<int>(rawlab::AgentRpcErrorCode::Busy));
        QCOMPARE(readRawDbBlob(), rawBefore);
        QVERIFY(!c2.agent()->restoreBeforeAgentEdit());

        // 选“沿用”之后，同一助手请求成功应用。
        c2.photoIdentity()->keepPreviousAdjustments(false);
        QVERIFY(!c2.photoIdentity()->decisionDialogOpen());
        QVERIFY(std::abs(c2.exposureEv() - 0.70) < 1e-3);

        const QJsonObject allowed = callRpcPumpingEvents(
            c2.agent()->endpointPath(), c2.agent()->bearerToken(),
            QStringLiteral("apply_edits"), applyParams, 2
        );
        QVERIFY2(allowed.contains(QStringLiteral("result")),
                 qPrintable(QJsonDocument(allowed).toJson(QJsonDocument::Compact)));
        QVERIFY(std::abs(c2.exposureEv() - 1.25) < 1e-3);
        QVERIFY(c2.worker().waitForIdle(5000));
    }

    // QML 集成检查：Main.qml 正常实例化 PhotoContentChangedDialog 与 StoreRecoveryBanner。
    void testQmlDialogAndRecoveryBannerMount() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
        QQmlApplicationEngine engine;
        QList<QQmlError> warnings;
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, [&](const QList<QQmlError>& w) { warnings.append(w); });
        engine.loadFromModule("RawLabLinux", "Main");
        QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load");
        QObject* root = engine.rootObjects().constFirst();
        QVERIFY(root->findChild<QObject*>(QStringLiteral("storeRecoveryBanner")) != nullptr);
        QObject* dialog = root->property("contentChangedDialog").value<QObject*>();
        QVERIFY(dialog != nullptr);
        QCOMPARE(dialog->objectName(), QStringLiteral("photoContentChangedDialog"));
    }

    // 测试 8：自己接回编辑不弹“外部编辑更新”；真的外部写库照样能看到。
    void test8_selfResolveSilentRealExternalEditDetected() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString dir = tempDir.filePath(QStringLiteral("photos"));
        QVERIFY(QDir().mkpath(dir));

        const QString pOrig = createSynthPng(QDir(dir).filePath(QStringLiteral("orig.png")), 81);
        const QString pOther = createSynthPng(QDir(dir).filePath(QStringLiteral("other.png")), 82);

        {
            rawlab::DevelopController c1;
            initController(c1, dataDir);
            c1.openFile(pOrig);
            c1.setExposureEv(0.65, false);
            QVERIFY(c1.flushPendingSave());
            QTRY_VERIFY_WITH_TIMEOUT(!c1.photoIdentity()->isBackfillActive(), 8000);
            QVERIFY(c1.photoIdentity()->waitForBackfillIdle(5000));
            QVERIFY(c1.worker().waitForIdle(5000));
        }

        const QString pRenamed = QDir(dir).filePath(QStringLiteral("renamed.png"));
        QVERIFY(QFile::rename(pOrig, pRenamed));

        rawlab::DevelopController c2;
        initController(c2, dataDir);
        // 打开另一张照片并留未保存草稿，再打开重命名照片触发 resolve 写库：不能误报外部编辑更新。
        c2.openFile(pOther);
        QTRY_VERIFY_WITH_TIMEOUT(c2.settledEpoch() > 0u, 15000);
        c2.openFile(pRenamed);
        QVERIFY(std::abs(c2.exposureEv() - 0.65) < 1e-3);
        c2.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QVERIFY(!c2.externalReloadBannerVisible());

        // 真的有外部进程修改 edits.db：能立刻检测到并同步（无草稿）或弹横幅（有草稿）。
        c2.setExposureEv(1.10, false);  // 未保存本地草稿
        {
            sony2fuji_store* ext = nullptr;
            QCOMPARE(sony2fuji_store_open(dataDir.toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &ext), SONY2FUJI_STATUS_OK);
            const rawlab::PosixFileIdentity idR = rawlab::readPosixFileIdentity(pRenamed);
            QJsonObject rec{
                {QStringLiteral("identity"), rawlab::identityToJson(idR)},
                {QStringLiteral("state"), QJsonObject{
                    {QStringLiteral("filmID"), QString()},
                    {QStringLiteral("settings"), QJsonObject{{QStringLiteral("exposure"), -0.95}}}
                }}
            };
            const QByteArray payload = QJsonDocument(rec).toJson(QJsonDocument::Compact);
            QCOMPARE(sony2fuji_edits_upsert(ext, idR.path.toUtf8().constData(), payload.constData()), SONY2FUJI_STATUS_OK);
            sony2fuji_store_close(ext);
        }
        c2.checkExternalStoreNow();
        QTRY_VERIFY_WITH_TIMEOUT(c2.externalReloadBannerVisible(), 3000);
        QVERIFY(c2.worker().waitForIdle(5000));
    }

    // 222-1 第 4 条：旧 edits.json 含甲/乙旧调整 -> 新版改甲、重置乙 -> CLI --sync-photo-edit 写丙 -> 甲乙保持新版状态。
    void testLegacyEditsJsonPlusCliSyncPreservesNewDbState() {
        const QString cliBin = discoverSony2FujiCli();
        if (cliBin.isEmpty()) {
            QFAIL("sony2fuji CLI binary not found in RAWLAB_LUTOOLS_BUILD_DIR");
        }
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString editsDir = QDir(dataDir).filePath(QStringLiteral("Edits"));
        const QString dir = tempDir.filePath(QStringLiteral("photos"));
        QVERIFY(QDir().mkpath(editsDir) && QDir().mkpath(dir));

        const QString pA = createSynthPng(QDir(dir).filePath(QStringLiteral("a.png")), 91);
        const QString pB = createSynthPng(QDir(dir).filePath(QStringLiteral("b.png")), 92);
        const QString pC = createSynthPng(QDir(dir).filePath(QStringLiteral("c.png")), 93);

        // 模拟旧版留下的 edits.json（甲 0.25，乙 0.50）。
        auto makeLegacyRec = [](const QString& p, double ev) {
            const rawlab::PosixFileIdentity id = rawlab::readPosixFileIdentity(p);
            return QJsonObject{
                {QStringLiteral("identity"), rawlab::identityToJson(id)},
                {QStringLiteral("state"), QJsonObject{
                    {QStringLiteral("filmID"), QString()},
                    {QStringLiteral("settings"), QJsonObject{
                        {QStringLiteral("processing"), QJsonObject{
                            {QStringLiteral("family"), QStringLiteral("rawlab")},
                            {QStringLiteral("quality"), QStringLiteral("standard")},
                            {QStringLiteral("version"), static_cast<int>(rawlab::kDefaultProcessingVersion)}
                        }},
                        {QStringLiteral("exposureMode"), QStringLiteral("sensor")},
                        {QStringLiteral("exposure"), ev}
                    }}
                }}
            };
        };
        const QString kA = rawlab::WorkspaceFolderModel::canonicalizePath(pA);
        const QString kB = rawlab::WorkspaceFolderModel::canonicalizePath(pB);
        QJsonObject legacyRoot{
            {QStringLiteral("version"), 1},
            {QStringLiteral("records"), QJsonObject{{kA, makeLegacyRec(pA, 0.25)}, {kB, makeLegacyRec(pB, 0.50)}}}
        };
        {
            QFile jf(QDir(editsDir).filePath(QStringLiteral("edits.json")));
            QVERIFY(jf.open(QIODevice::WriteOnly | QIODevice::Truncate));
            jf.write(QJsonDocument(legacyRoot).toJson(QJsonDocument::Indented));
        }

        // 新版打开：把甲改到 1.15，把乙重置。
        {
            rawlab::DevelopController ctrl;
            initController(ctrl, dataDir);
            ctrl.openFile(pA);
            QVERIFY(std::abs(ctrl.exposureEv() - 0.25) < 1e-3);
            ctrl.setExposureEv(1.15, false);
            QVERIFY(ctrl.flushPendingSave());

            ctrl.openFile(pB);
            QVERIFY(std::abs(ctrl.exposureEv() - 0.50) < 1e-3);
            ctrl.resetAdjustments();
            QVERIFY(ctrl.flushPendingSave());
            QVERIFY(ctrl.worker().waitForIdle(5000));
        }

        // 先确认乙在重置后确实已从 edits.db 删除，再跑 CLI 同步，防止测试误判。
        {
            rawlab::EditStoreBridge preVerify;
            preVerify.setDataDir(dataDir);
            rawlab::CatalogRepository preCat;
            rawlab::DarkroomState preSt{};
            QVERIFY(!preVerify.loadPhotoEdit(pB, preCat, preSt, nullptr, true, true));
        }

        // 用真实 CLI --sync-photo-edit 给丙存一次（-0.60），会触发旧 edits.json 合并检查。
        QVERIFY(runCliSyncExposure(cliBin, dataDir, pC, -0.60, tempDir.path()));

        // 验证甲仍是 1.15，乙仍是重置后的中性，丙是 -0.60。
        rawlab::EditStoreBridge verify;
        verify.setDataDir(dataDir);
        rawlab::CatalogRepository cat;
        rawlab::DarkroomState stA{}, stB{}, stC{};
        QVERIFY(verify.loadPhotoEdit(pA, cat, stA, nullptr, true, true));
        QVERIFY(std::abs(stA.params.exposureEv - 1.15f) < 1e-3f);
        QVERIFY(!verify.loadPhotoEdit(pB, cat, stB, nullptr, true, true));
        QVERIFY(verify.loadPhotoEdit(pC, cat, stC, nullptr, true, true));
        QVERIFY(std::abs(stC.params.exposureEv - (-0.60f)) < 1e-3f);
    }
};

QTEST_MAIN(PhotoIdentityTests)
#include "photo_identity_tests.moc"
