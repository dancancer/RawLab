#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/Store/EditStoreServices.h"
#include "Bridge/Store/PhotoIdentityController.h"
#include "Bridge/Store/SharedEditStore.h"
#include "Workspace/PhotoFileIdentity.h"
#include "Workspace/WorkspaceFolderModel.h"
#include "sony2fuji_c.h"
#include "sony2fuji_photo_identity.h"
#include "sony2fuji_store_backup.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QQmlExtensionPlugin>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <set>
#include <thread>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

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

// 写一个固定大小、内容按 seed 唯一的小 BMP/RAW 样式字节文件（用于 3000 条等大小基准和 2000 张扫描基准）。
QString createFixedSizeFile(const QString& path, uint32_t seed, size_t sizeBytes = 4096u) {
    QByteArray buf(static_cast<qsizetype>(sizeBytes), '\0');
    // 写入合法小 PNG 很难严格等字节，等大小性能测试直接写标准扩展名 .arw 即可测出核心 resolve 与文件夹扫描耗时。
    for (size_t i = 0; i < sizeBytes; ++i) {
        buf[static_cast<qsizetype>(i)] = static_cast<char>((seed * 131u + i * 17u) & 0xFFu);
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    if (f.write(buf) != buf.size()) return {};
    f.close();
    return path;
}

}  // namespace

class PhotoIdentityServicesTests : public QObject {
    Q_OBJECT

private slots:
    // 测试 6：补算——只用一个句柄、会停、导出时暂停、保存后会再跑、收尾时来的保存不漏。
    void test6_backfillSingleHandlePausePostSaveAndTailRace() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString dir = tempDir.filePath(QStringLiteral("photos"));
        QVERIFY(QDir().mkpath(dir));

        const QString p1 = createSynthPng(QDir(dir).filePath(QStringLiteral("bf1.png")), 1);
        const QString p2 = createSynthPng(QDir(dir).filePath(QStringLiteral("bf2.png")), 2);
        const QString p3 = createSynthPng(QDir(dir).filePath(QStringLiteral("bf3.png")), 3);
        const QString p4 = createSynthPng(QDir(dir).filePath(QStringLiteral("bf4.png")), 4);

        rawlab::DevelopController ctrl;
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(128);
        ctrl.setAutoSaveTimerEnabled(false);

        std::mutex obsMutex;
        std::set<void*> seenHandles;
        std::atomic<int> stepCount{0};
        std::atomic<int> passFinishCount{0};
        std::atomic<bool> injectTailSaveOnce{false};

        rawlab::BackfillOptions opts{};
        opts.initialDelayMs = 20;
        opts.stepIntervalMs = 15;
        opts.writeDebounceMs = 40;
        opts.maxItemsPerStep = 1u;
        opts.onStep = [&](const rawlab::BackfillStepInfo& step, void* handlePtr) {
            {
                std::lock_guard<std::mutex> lk(obsMutex);
                seenHandles.insert(handlePtr);
            }
            stepCount.fetch_add(1, std::memory_order_relaxed);
            // 模拟“一轮快结束时正好又有保存”：在 doneForSession 那一步回调里立刻写库。
            if (step.doneForSession && injectTailSaveOnce.exchange(false, std::memory_order_acq_rel)) {
                rawlab::EditStoreBridge tailBridge;
                tailBridge.setDataDir(dataDir);
                rawlab::DarkroomState st{};
                st.params.exposureEv = 0.88f;
                (void)tailBridge.savePhotoEdit(p4, st, true);
            }
        };
        opts.onFinished = [&](bool stoppedByError) {
            if (!stoppedByError) {
                passFinishCount.fetch_add(1, std::memory_order_relaxed);
            }
        };

        ctrl.photoIdentity()->configureBackfillForTesting(opts);
        ctrl.setDataDir(dataDir);

        void* controllerHandle = ctrl.photoIdentity()->activeStoreHandleForTesting();
        QVERIFY(controllerHandle != nullptr);

        // 等待初始空库轮自动停下。
        QTRY_VERIFY_WITH_TIMEOUT(passFinishCount.load() >= 1, 5000);
        QVERIFY(!ctrl.photoIdentity()->isBackfillActive());

        // 导出暂停期间保存 p1：补算不能跑；恢复后才会跑并停下。
        const int stepsBeforePause = stepCount.load();
        ctrl.photoIdentity()->setSingleExportPaused(true);
        ctrl.openFile(p1);
        ctrl.setExposureEv(0.40, false);
        QVERIFY(ctrl.flushPendingSave());
        QTest::qWait(120);
        QCOMPARE(stepCount.load(), stepsBeforePause);

        ctrl.photoIdentity()->setSingleExportPaused(false);
        QTRY_VERIFY_WITH_TIMEOUT(stepCount.load() > stepsBeforePause && !ctrl.photoIdentity()->isBackfillActive(), 5000);

        // 保存后自动续跑 + 收尾时刻来保存 p4 不能漏。
        injectTailSaveOnce.store(true, std::memory_order_release);
        const int stepsBeforeTailTest = stepCount.load();
        ctrl.openFile(p2);
        ctrl.setExposureEv(0.55, false);
        QVERIFY(ctrl.flushPendingSave());
        ctrl.openFile(p3);
        ctrl.setExposureEv(-0.35, false);
        QVERIFY(ctrl.flushPendingSave());

        QTRY_VERIFY_WITH_TIMEOUT(!injectTailSaveOnce.load() && !ctrl.photoIdentity()->isBackfillActive(), 8000);
        QVERIFY(ctrl.photoIdentity()->waitForBackfillIdle(5000));
        QVERIFY(stepCount.load() >= stepsBeforeTailTest + 3);

        // 验证全过程只用同一个句柄。
        {
            std::lock_guard<std::mutex> lk(obsMutex);
            QCOMPARE(seenHandles.size(), static_cast<size_t>(1));
            QCOMPARE(*seenHandles.begin(), controllerHandle);
        }

        // 验证收尾时写入的 p4 确实被补上指纹：改名后新控制器能认出来！
        const QString p4Renamed = QDir(dir).filePath(QStringLiteral("bf4_renamed.png"));
        QVERIFY(QFile::rename(p4, p4Renamed));
        rawlab::EditStoreBridge verify;
        verify.setDataDir(dataDir);
        rawlab::DarkroomState st4{};
        QVERIFY(verify.loadPhotoEdit(p4Renamed, rawlab::CatalogRepository{}, st4, nullptr, true, true));
        QVERIFY(std::abs(st4.params.exposureEv - 0.88f) < 1e-3f);
        QVERIFY(ctrl.worker().waitForIdle(5000));
    }

    // 补充单第 1 条：补算进行中被暂停打断、又在回到 workerLoop 前立刻解除暂停时，不能停住，必须继续补完。
    void test6b_backfillCancelledByBriefPauseResumesToCompletion() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString dir = tempDir.filePath(QStringLiteral("photos"));
        QVERIFY(QDir().mkpath(dir));

        // 写入 240 个 256 KiB 文件的未补算编辑记录，让单步 backfill_step 持续数十毫秒，
        // 在中途高频短暂停顿并立刻解除，确保命中 SONY2FUJI_STATUS_CANCELLED 且回到锁内时 pauseTokens_ 已空。
        QStringList paths;
        {
            const auto store = rawlab::SharedEditStore::acquire(dataDir);
            QVERIFY(store && store->isOpen());
            for (int i = 0; i < 240; ++i) {
                const QString p = createFixedSizeFile(
                    QDir(dir).filePath(QStringLiteral("pulse_%1.arw").arg(i, 3, 10, QLatin1Char('0'))),
                    static_cast<uint32_t>(500 + i),
                    262144u
                );
                QVERIFY(!p.isEmpty());
                paths.push_back(p);
                const rawlab::PosixFileIdentity id = rawlab::readPosixFileIdentity(p);
                QJsonObject rec{
                    {QStringLiteral("identity"), rawlab::identityToJson(id)},
                    {QStringLiteral("state"), QJsonObject{
                        {QStringLiteral("filmID"), QString()},
                        {QStringLiteral("settings"), QJsonObject{{QStringLiteral("exposure"), 0.42}}}
                    }}
                };
                const QByteArray payload = QJsonDocument(rec).toJson(QJsonDocument::Compact);
                QCOMPARE(sony2fuji_edits_upsert(store->rawHandle(), id.path.toUtf8().constData(), payload.constData()),
                         SONY2FUJI_STATUS_OK);
            }
        }
        rawlab::SharedEditStore::releaseForDataDir(dataDir);

        rawlab::DevelopController ctrl;
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(128);
        ctrl.setAutoSaveTimerEnabled(false);

        std::atomic<bool> finished{false};
        std::atomic<bool> firstStepDone{false};
        rawlab::BackfillOptions opts{};
        opts.initialDelayMs = 1;
        opts.stepIntervalMs = 2;
        opts.writeDebounceMs = 30;
        opts.maxItemsPerStep = 16u;
        opts.onStep = [&](const rawlab::BackfillStepInfo&, void*) {
            firstStepDone.store(true, std::memory_order_release);
        };
        opts.onFinished = [&](bool) { finished.store(true, std::memory_order_release); };
        ctrl.photoIdentity()->configureBackfillForTesting(opts);
        ctrl.setDataDir(dataDir);

        // 等第一步真实完成（说明启动备份锁已放开、workerLoop 正在稳定步进），再在后续步进里
        // 发 2us 暂停 / 20us 恢复的极短脉冲：cancel_cb 一旦命中 true，2us 内 pauseTokens_ 即清空，
        // 赶在 C++ 异常栈展开回到 workerLoop 锁内前恢复为空。
        std::atomic<bool> stopPulser{false};
        std::thread pulser([&] {
            while (!firstStepDone.load(std::memory_order_acquire) &&
                   !stopPulser.load(std::memory_order_acquire) &&
                   !finished.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            // 等 stepIntervalMs(2ms) 后第 2 步进入 backfill_step 再发脉冲，避免一直推迟 wakeAt_。
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(80);
            auto spinUs = [](int us) {
                const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
                while (std::chrono::steady_clock::now() < until) {
                    std::this_thread::yield();
                }
            };
            while (!stopPulser.load(std::memory_order_acquire) &&
                   !finished.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) {
                ctrl.photoIdentity()->setSingleExportPaused(true);
                spinUs(2);
                ctrl.photoIdentity()->setSingleExportPaused(false);
                spinUs(20);
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.photoIdentity()->isBackfillActive(), 15000);
        stopPulser.store(true, std::memory_order_release);
        if (pulser.joinable()) {
            pulser.join();
        }
        QVERIFY(ctrl.photoIdentity()->waitForBackfillIdle(5000));
        QVERIFY(finished.load(std::memory_order_acquire));

        // 验证最后一张也真的补上了指纹（改名后立刻能认出来，没有因为中途被取消而停在半路）。
        const QString lastMoved = QDir(dir).filePath(QStringLiteral("pulse_last_renamed.arw"));
        QVERIFY(QFile::rename(paths.constLast(), lastMoved));
        rawlab::EditStoreBridge verify;
        verify.setDataDir(dataDir);
        rawlab::DarkroomState st{};
        QVERIFY(verify.loadPhotoEdit(lastMoved, rawlab::CatalogRepository{}, st, nullptr, true, true));
        QVERIFY(std::abs(st.params.exposureEv - 0.42f) < 1e-3f);
    }

    // 补充单第 3 条：构造 DevelopController 后立刻 setDataDir(乙)，不能在默认 XDG 目录甲建库或建备份。
    void test3_constructorDoesNotTouchDefaultXdgDataDirBeforeSetDataDir() {
        QTemporaryDir dirA;
        QTemporaryDir dirB;
        QVERIFY(dirA.isValid() && dirB.isValid());

        const QByteArray oldRawlabDir = qgetenv("RAWLAB_DATA_DIR");
        const QByteArray oldXdg = qgetenv("XDG_DATA_HOME");
        auto restoreEnv = qScopeGuard([&] {
            if (oldRawlabDir.isNull()) qunsetenv("RAWLAB_DATA_DIR");
            else qputenv("RAWLAB_DATA_DIR", oldRawlabDir);
            if (oldXdg.isNull()) qunsetenv("XDG_DATA_HOME");
            else qputenv("XDG_DATA_HOME", oldXdg);
        });
        qunsetenv("RAWLAB_DATA_DIR");
        qputenv("XDG_DATA_HOME", dirA.path().toUtf8());

        {
            rawlab::DevelopController ctrl;
            ctrl.setDataDir(dirB.path());
            for (int i = 0; i < 5; ++i) {
                QCoreApplication::processEvents();
                QTest::qWait(10);
            }
            QVERIFY(ctrl.photoIdentity()->waitForPendingBackup(5000));
            QVERIFY(ctrl.photoIdentity()->waitForBackfillIdle(5000));
        }

        const QDir defaultRawLabDir(QDir(dirA.path()).filePath(QStringLiteral("RawLab")));
        QVERIFY2(!QFileInfo::exists(defaultRawLabDir.filePath(QStringLiteral("Edits/edits.db"))),
                 "Constructor must not create Edits/edits.db in default XDG_DATA_HOME when setDataDir is called");
        QVERIFY2(!QFileInfo::exists(defaultRawLabDir.filePath(QStringLiteral("Edits/Backups"))),
                 "Constructor must not create Edits/Backups in default XDG_DATA_HOME when setDataDir is called");
    }

    // 测试 7：每日备份（启动一次、同日不重复、跨天首次保存再来一次）与恢复提示（只出现一次、三句话正确）。
    void test7_dailyBackupScheduleAndRecoveryNoticeOnce() {
        // 先验证三种恢复提示文案与 Mac 一致（中文和英文各核对一遍，不依赖宿主机 LANG）。
        {
            const QLocale prevLocale;
            auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(prevLocale); });
            rawlab::StoreRecoveryNoticeInfo n1{true, QStringLiteral("2027-01-01"), QString()};
            rawlab::StoreRecoveryNoticeInfo n2{true, QStringLiteral("2027-01-01"), QStringLiteral("edits.db.corrupt-1")};
            rawlab::StoreRecoveryNoticeInfo n3{false, QString(), QStringLiteral("edits.db.corrupt-2")};

            QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
            QVERIFY(rawlab::PhotoIdentityController::formatRecoveryNoticeMessage(n1).contains(QStringLiteral("2027-01-01")));
            QVERIFY(rawlab::PhotoIdentityController::formatRecoveryNoticeMessage(n1).contains(QStringLiteral("没有找到编辑库")));
            QVERIFY(rawlab::PhotoIdentityController::formatRecoveryNoticeMessage(n2).contains(QStringLiteral("2027-01-01")));
            QVERIFY(rawlab::PhotoIdentityController::formatRecoveryNoticeMessage(n2).contains(QStringLiteral("编辑库损坏")));
            QVERIFY(rawlab::PhotoIdentityController::formatRecoveryNoticeMessage(n3).contains(QStringLiteral("新建一个空库")));

            QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
            QVERIFY(rawlab::PhotoIdentityController::formatRecoveryNoticeMessage(n1).contains(QStringLiteral("2027-01-01")));
            QVERIFY(rawlab::PhotoIdentityController::formatRecoveryNoticeMessage(n2).contains(QStringLiteral("2027-01-01")));
            QVERIFY(!rawlab::PhotoIdentityController::formatRecoveryNoticeMessage(n3).isEmpty());
        }

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString dir = tempDir.filePath(QStringLiteral("photos"));
        QVERIFY(QDir().mkpath(dir));
        const QString p1 = createSynthPng(QDir(dir).filePath(QStringLiteral("bk1.png")), 11);

        // 先写一条编辑记录，保证非空库。
        {
            rawlab::EditStoreBridge seed;
            seed.setDataDir(dataDir);
            rawlab::DarkroomState st{};
            st.params.exposureEv = 0.75f;
            QVERIFY(seed.savePhotoEdit(p1, st, true));
        }

        std::mutex clockMutex;
        QString fakeDay = QStringLiteral("2027-01-02");
        std::atomic<int> backupRunCount{0};

        {
            rawlab::DevelopController ctrl;
            ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
            ctrl.setPreviewLongEdge(128);
            ctrl.setAutoSaveTimerEnabled(false);
            ctrl.setDataDir(dataDir);
            QVERIFY(ctrl.photoIdentity()->waitForPendingBackup(5000));

            // 注入日期提供器，启动时跑一次。
            ctrl.photoIdentity()->startDailyBackupWithProvider(
                [&]() {
                    std::lock_guard<std::mutex> lk(clockMutex);
                    return fakeDay;
                },
                [&](const rawlab::StoreBackupOutcome&) {
                    backupRunCount.fetch_add(1, std::memory_order_relaxed);
                }
            );
            QTRY_COMPARE_WITH_TIMEOUT(backupRunCount.load(), 1, 5000);
            QVERIFY(ctrl.photoIdentity()->waitForPendingBackup(5000));

            // 同一天再保存两次：不再触发备份。
            ctrl.openFile(p1);
            ctrl.setExposureEv(0.95, false);
            QVERIFY(ctrl.flushPendingSave());
            ctrl.setExposureEv(1.05, false);
            QVERIFY(ctrl.flushPendingSave());
            QVERIFY(ctrl.photoIdentity()->waitForPendingBackup(5000));
            QCOMPARE(backupRunCount.load(), 1);

            // 跨天后第一次保存：再触发一次。
            {
                std::lock_guard<std::mutex> lk(clockMutex);
                fakeDay = QStringLiteral("2027-01-03");
            }
            ctrl.setExposureEv(1.25, false);
            QVERIFY(ctrl.flushPendingSave());
            QTRY_COMPARE_WITH_TIMEOUT(backupRunCount.load(), 2, 5000);
            QVERIFY(ctrl.photoIdentity()->waitForPendingBackup(5000));

            // 确认备份目录里真的生成了 edits-YYYY-MM-DD.db。
            const QDir backupsDir(QDir(dataDir).filePath(QStringLiteral("Edits/Backups")));
            QVERIFY(backupsDir.exists());
            QVERIFY(!backupsDir.entryList({QStringLiteral("edits-*.db")}, QDir::Files).isEmpty());
            QVERIFY(ctrl.worker().waitForIdle(5000));
        }

        // 释放常驻句柄并破坏 edits.db，模拟下次启动损坏自动恢复。
        rawlab::SharedEditStore::releaseForDataDir(dataDir);
        const QString editsDbPath = QDir(dataDir).filePath(QStringLiteral("Edits/edits.db"));
        QVERIFY(QFile::remove(editsDbPath));
        (void)QFile::remove(editsDbPath + QStringLiteral("-wal"));
        (void)QFile::remove(editsDbPath + QStringLiteral("-shm"));
        {
            QFile corrupt(editsDbPath);
            QVERIFY(corrupt.open(QIODevice::WriteOnly | QIODevice::Truncate));
            corrupt.write("NOT_A_VALID_SQLITE_DATABASE_HEADER_AT_ALL");
        }

        // 新建主窗口控制器：后台取出恢复提示并显示横幅，可关闭。
        {
            rawlab::DevelopController cRecover;
            cRecover.setGpuMode(SONY2FUJI_GPU_OFF);
            cRecover.setPreviewLongEdge(128);
            cRecover.setDataDir(dataDir);
            QTRY_VERIFY_WITH_TIMEOUT(cRecover.photoIdentity()->recoveryBannerVisible(), 5000);
            QVERIFY(!cRecover.photoIdentity()->recoveryNoticeMessage().isEmpty());
            cRecover.photoIdentity()->dismissRecoveryNotice();
            QVERIFY(!cRecover.photoIdentity()->recoveryBannerVisible());
            QVERIFY(cRecover.photoIdentity()->waitForPendingBackup(5000));
        }

        // 再建第三个控制器：提示已被消费，不再重复出现。
        rawlab::SharedEditStore::releaseForDataDir(dataDir);
        {
            rawlab::DevelopController cThird;
            cThird.setGpuMode(SONY2FUJI_GPU_OFF);
            cThird.setPreviewLongEdge(128);
            cThird.setDataDir(dataDir);
            QVERIFY(cThird.photoIdentity()->waitForPendingBackup(5000));
            QCoreApplication::processEvents();
            QVERIFY(!cThird.photoIdentity()->recoveryBannerVisible());
        }
    }

    // 测试 9：性能——3000 条等大小编辑时认新图 <= 30ms；2000 张未编辑照片文件夹扫描不变慢。
    void test9_performanceResolve3000AndScan2000Unedited() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString scanDir = tempDir.filePath(QStringLiteral("scan2000"));
        const QString probeDir = tempDir.filePath(QStringLiteral("probe"));
        QVERIFY(QDir().mkpath(scanDir) && QDir().mkpath(probeDir));

        // 9a: 写入 3000 条等大小（4096 字节）编辑记录（不逐个落盘 3000 个原图，仅写入合成身份，与未补算大库一致）。
        {
            const auto store = rawlab::SharedEditStore::acquire(dataDir);
            QVERIFY(store && store->isOpen());
            for (int i = 0; i < 3000; ++i) {
                const QString fakePath = QStringLiteral("/nonexistent/rawlab-bench/photo_%1.arw").arg(i, 4, 10, QLatin1Char('0'));
                QJsonObject idObj{
                    {QStringLiteral("fileNumber"), static_cast<qint64>(100000 + i)},
                    {QStringLiteral("modified"), 780000000.0 + static_cast<double>(i)},
                    {QStringLiteral("path"), fakePath},
                    {QStringLiteral("size"), 4096}
                };
                QJsonObject rec{
                    {QStringLiteral("identity"), idObj},
                    {QStringLiteral("state"), QJsonObject{
                        {QStringLiteral("filmID"), QString()},
                        {QStringLiteral("settings"), QJsonObject{{QStringLiteral("exposure"), 0.25}}}
                    }}
                };
                const QByteArray payload = QJsonDocument(rec).toJson(QJsonDocument::Compact);
                QCOMPARE(sony2fuji_edits_upsert(store->rawHandle(), fakePath.toUtf8().constData(), payload.constData()),
                         SONY2FUJI_STATUS_OK);
            }
        }

        const QString brandNewSameSize = createFixedSizeFile(QDir(probeDir).filePath(QStringLiteral("new_probe.arw")), 99999u, 4096u);
        QVERIFY(!brandNewSameSize.isEmpty());

        rawlab::EditStoreBridge bridge;
        bridge.setDataDir(dataDir);
        // 预热一次索引同步（真实使用中常驻句柄已同步）。
        rawlab::PhotoIdentityResolutionInfo warmInfo{};
        (void)bridge.resolvePhotoIdentityOnly(brandNewSameSize, false, warmInfo);

        const QString brandNew2 = createFixedSizeFile(QDir(probeDir).filePath(QStringLiteral("new_probe_2.arw")), 88888u, 4096u);
        QVERIFY(!brandNew2.isEmpty());
        QElapsedTimer resolveTimer;
        resolveTimer.start();
        rawlab::PhotoIdentityResolutionInfo resInfo{};
        QVERIFY(bridge.resolvePhotoIdentityOnly(brandNew2, false, resInfo));
        const double resolveMs = static_cast<double>(resolveTimer.nsecsElapsed()) / 1e6;
        std::printf("[PERF] resolve new equal-size photo against 3000 records: %.2f ms\n", resolveMs);
        std::fflush(stdout);
        QVERIFY(!resInfo.found);
        QVERIFY2(resolveMs <= 30.0, qPrintable(QStringLiteral("resolve took %1 ms (> 30 ms)").arg(resolveMs, 0, 'f', 2)));

        // 9b: 2000 张未编辑照片的文件夹扫描耗时（与旧版纯目录扫相比不额外读图，且在 3000 条库下仍不额外读盘）。
        for (int i = 0; i < 2000; ++i) {
            const QString p = QDir(scanDir).filePath(QStringLiteral("unedited_%1.jpg").arg(i, 4, 10, QLatin1Char('0')));
            QVERIFY(!createFixedSizeFile(p, static_cast<uint32_t>(i + 1), 512u).isEmpty());
        }

        rawlab::WorkspaceFolderModel model;
        model.setDataDir(dataDir);
        QElapsedTimer scanTimer;
        scanTimer.start();
        QVERIFY(model.selectFolder(scanDir));
        const double scanMs = static_cast<double>(scanTimer.nsecsElapsed()) / 1e6;
        std::printf("[PERF] WorkspaceFolderModel::selectFolder(2000 unedited photos, 3000-edit DB): %.2f ms (candidates=%lld)\n",
                    scanMs, static_cast<long long>(model.pendingIdentityCandidates().size()));
        std::fflush(stdout);
        QCOMPARE(model.totalPhotoCount(), 2000);
        QCOMPARE(model.pendingIdentityCandidates().size(), 0);
        QVERIFY2(scanMs < 1500.0, qPrintable(QStringLiteral("2000-photo scan too slow: %1 ms").arg(scanMs, 0, 'f', 2)));
    }
};

QTEST_MAIN(PhotoIdentityServicesTests)
#include "photo_identity_services_tests.moc"
