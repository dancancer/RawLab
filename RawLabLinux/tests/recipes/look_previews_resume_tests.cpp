#include "Bridge/DevelopController.h"
#include "Bridge/Recipes/LookPreviewController.h"

#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickStyle>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <cmath>

using namespace rawlab;

namespace {

QString fixturePath(const QString& rel) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT)).filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(rel));
}

double compareMae(const QImage& aIn, const QImage& bIn) {
    if (aIn.isNull() || bIn.isNull()) return -1.0;
    const QImage a = aIn.convertToFormat(QImage::Format_RGBA8888);
    const QImage b = bIn.scaled(a.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                        .convertToFormat(QImage::Format_RGBA8888);
    if (a.size() != b.size() || a.isNull() || b.isNull()) return -1.0;
    double sum = 0.0;
    const size_t total = static_cast<size_t>(a.width()) * static_cast<size_t>(a.height()) * 3u;
    if (total == 0u) return -1.0;
    for (int y = 0; y < a.height(); ++y) {
        const uchar* pa = a.constScanLine(y);
        const uchar* pb = b.constScanLine(y);
        for (int x = 0; x < a.width(); ++x) {
            for (int c = 0; c < 3; ++c) {
                sum += std::abs(static_cast<double>(pa[x * 4 + c]) - static_cast<double>(pb[x * 4 + c]));
            }
        }
    }
    return sum / static_cast<double>(total);
}

bool waitSettled(DevelopController& ctrl, int timeoutMs = 20000) {
    return QTest::qWaitFor([&ctrl] {
        return ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.settledEpoch() > 0u && !ctrl.busy();
    }, timeoutMs);
}

bool waitLookPreviewsSettled(DevelopController& ctrl, int timeoutMs = 20000) {
    return QTest::qWaitFor([&ctrl] {
        auto* lp = ctrl.lookPreviews();
        return lp != nullptr &&
               !lp->isRunning() &&
               lp->pendingMasterRecipeIds().isEmpty() &&
               lp->pendingBundledLookIds().isEmpty() &&
               !ctrl.busy();
    }, timeoutMs);
}

struct ReadOnlyGuard {
    QString dirPath;
    QString filePath;
    ~ReadOnlyGuard() {
        const auto dirWritable = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
        const auto fileWritable = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
        if (!dirPath.isEmpty()) QFile::setPermissions(dirPath, dirWritable);
        if (!filePath.isEmpty()) QFile::setPermissions(filePath, fileWritable);
    }
};

}  // namespace

class LookPreviewsResumeTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
    }

    // 1. 默认 200ms 防抖会合并连续参数改动，打开面板时直接启动，全部算完后计时器停下不空转。
    void testDefault200msDebounceCoalescingAndImmediatePanelOpen() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dng = tmp.filePath(QStringLiteral("debounce.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), dng));

        DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(240);
        ctrl.setAutoSaveTimerEnabled(false);

        auto* lp = ctrl.lookPreviews();
        QVERIFY(lp != nullptr);
        lp->setNeighborPadding(0);

        const QString r0 = ctrl.masterRecipes().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString r1 = ctrl.masterRecipes().at(1).toMap().value(QStringLiteral("id")).toString();
        const QString b0 = ctrl.bundledLooks().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString b1 = ctrl.bundledLooks().at(1).toMap().value(QStringLiteral("id")).toString();

        ctrl.openFile(dng);
        QVERIFY(waitSettled(ctrl));
        lp->setVisibleMasterRecipeIds({r0, r1});
        lp->setVisibleBundledLookIds({b0, b1});
        QCOMPARE(lp->renderDispatchCount(), uint64_t(0u));
        QCOMPARE(lp->isDebounceActive(), false);

        // 默认 200ms 防抖下，打开面板必须立即直通派发第一张，无需等待 200ms。
        lp->setPanelVisible(true);
        QCOMPARE(lp->renderDispatchCount(), uint64_t(1u));
        QVERIFY(lp->isRunning());
        QVERIFY(waitLookPreviewsSettled(ctrl));
        QCOMPARE(lp->renderDispatchCount(), uint64_t(4u));
        QCOMPARE(lp->isDebounceActive(), false);

        // 空闲期不能继续转动计时器。
        QTest::qWait(260);
        QCOMPARE(lp->isDebounceActive(), false);
        QCOMPARE(lp->renderDispatchCount(), uint64_t(4u));

        const QImage b0Initial = lp->liveImage(LookPreviewDomain::BundledLook, b0);
        QVERIFY(!b0Initial.isNull());

        // 连续两次改曝光间隔小于 200ms：第一次改动被防抖合并，只为最终参数算一轮 4 张。
        ctrl.setExposureEv(0.45, false);
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(lp->renderDispatchCount(), uint64_t(4u));
        QCOMPARE(lp->isDebounceActive(), true);

        QTest::qWait(60);
        QCOMPARE(lp->renderDispatchCount(), uint64_t(4u));

        ctrl.setExposureEv(1.45, false);
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(lp->renderDispatchCount(), uint64_t(4u));
        QCOMPARE(lp->isDebounceActive(), true);

        QVERIFY(waitLookPreviewsSettled(ctrl));
        QCOMPARE(lp->renderDispatchCount(), uint64_t(8u));
        QCOMPARE(lp->isDebounceActive(), false);

        const QImage b0Updated = lp->liveImage(LookPreviewDomain::BundledLook, b0);
        QVERIFY(!b0Updated.isNull());
        QVERIFY(compareMae(b0Initial, b0Updated) > 5.0);

        QTest::qWait(260);
        QCOMPARE(lp->isDebounceActive(), false);
        QCOMPARE(lp->renderDispatchCount(), uint64_t(8u));
    }

    // 2. 轻度放大、平移与切回适屏后，未算完的小图自动续算，旧参数小图全部换成新图，算完停表。
    void testZoomPanAndFitResumeAndIdleTimerStop() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dng = tmp.filePath(QStringLiteral("zoom-resume.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), dng));

        DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);

        auto* lp = ctrl.lookPreviews();
        QVERIFY(lp != nullptr);
        lp->setNeighborPadding(1);

        const QString r0 = ctrl.masterRecipes().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString r1 = ctrl.masterRecipes().at(1).toMap().value(QStringLiteral("id")).toString();
        const QString r2 = ctrl.masterRecipes().at(2).toMap().value(QStringLiteral("id")).toString();
        const QString b0 = ctrl.bundledLooks().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString b1 = ctrl.bundledLooks().at(1).toMap().value(QStringLiteral("id")).toString();
        const QString b2 = ctrl.bundledLooks().at(2).toMap().value(QStringLiteral("id")).toString();
        const QString b3 = ctrl.bundledLooks().at(3).toMap().value(QStringLiteral("id")).toString();

        ctrl.openFile(dng);
        QVERIFY(waitSettled(ctrl));
        lp->setVisibleMasterRecipeIds({r0, r1, r2});
        lp->setVisibleBundledLookIds({b0, b1, b2, b3});

        // 初次开面板开始渲染后立刻轻度放大并平移：detailRoiTimer_ 80ms 后会提前返回且不调 onEditorIdle()。
        lp->setPanelVisible(true);
        QVERIFY(lp->isRunning());
        ctrl.setZoomScale(1.15);
        ctrl.panBy(16.0, -10.0);
        QTest::qWait(110);

        // 小图控制器必须依靠自身的重查计时器自动接续算完所有可见项。
        QVERIFY(waitLookPreviewsSettled(ctrl, 15000));
        for (const QString& id : {r0, r1, r2}) {
            QVERIFY(lp->hasLiveImage(LookPreviewDomain::MasterRecipe, id));
        }
        for (const QString& id : {b0, b1, b2, b3}) {
            QVERIFY(lp->hasLiveImage(LookPreviewDomain::BundledLook, id));
        }
        QCOMPARE(lp->isDebounceActive(), false);

        const QImage r0Old = lp->liveImage(LookPreviewDomain::MasterRecipe, r0);
        const QImage b0Old = lp->liveImage(LookPreviewDomain::BundledLook, b0);
        const QImage b1Old = lp->liveImage(LookPreviewDomain::BundledLook, b1);
        const QImage b2Old = lp->liveImage(LookPreviewDomain::BundledLook, b2);

        // 改曝光后继续轻度放大/平移，再切回适屏：所有旧参数卡片必须全部更新，不能停在旧图。
        ctrl.setExposureEv(1.65, false);
        QVERIFY(waitSettled(ctrl));
        ctrl.setZoomScale(1.22);
        ctrl.panBy(-12.0, 14.0);
        QTest::qWait(110);
        ctrl.toggleFitActual();
        QCOMPARE(ctrl.fitMode(), true);

        QVERIFY(waitLookPreviewsSettled(ctrl, 15000));
        QVERIFY(compareMae(r0Old, lp->liveImage(LookPreviewDomain::MasterRecipe, r0)) > 5.0);
        QVERIFY(compareMae(b0Old, lp->liveImage(LookPreviewDomain::BundledLook, b0)) > 5.0);
        QVERIFY(compareMae(b1Old, lp->liveImage(LookPreviewDomain::BundledLook, b1)) > 5.0);
        QVERIFY(compareMae(b2Old, lp->liveImage(LookPreviewDomain::BundledLook, b2)) > 5.0);

        // 空闲且无待算项时计时器必须停下；清空照片后同样不留计时器。
        QCOMPARE(lp->isDebounceActive(), false);
        const uint64_t dispatchesDone = lp->renderDispatchCount();
        QTest::qWait(260);
        QCOMPARE(lp->isDebounceActive(), false);
        QCOMPARE(lp->renderDispatchCount(), dispatchesDone);

        ctrl.clearPhoto();
        QCOMPARE(lp->isDebounceActive(), false);
        QCOMPARE(lp->cachedCount(), size_t(0u));
    }

    // 3. 批量导出期间让路不派发任何小图渲染，导出结束后自动续算并停下计时器。
    void testBatchExportYieldsAndResumesAutomatically() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString photoDir = tmp.filePath(QStringLiteral("photos"));
        const QString outDir = tmp.filePath(QStringLiteral("batch-out"));
        QVERIFY(QDir().mkpath(photoDir));
        const QString srcDng = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        for (int i = 0; i < 6; ++i) {
            QVERIFY(QFile::copy(srcDng, QDir(photoDir).filePath(QStringLiteral("p%1.dng").arg(i))));
        }

        DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(240);
        ctrl.setAutoSaveTimerEnabled(false);

        auto* lp = ctrl.lookPreviews();
        QVERIFY(lp != nullptr);
        lp->setNeighborPadding(0);

        const QString r0 = ctrl.masterRecipes().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString r1 = ctrl.masterRecipes().at(1).toMap().value(QStringLiteral("id")).toString();
        const QString b0 = ctrl.bundledLooks().at(0).toMap().value(QStringLiteral("id")).toString();
        const QString b1 = ctrl.bundledLooks().at(1).toMap().value(QStringLiteral("id")).toString();

        ctrl.openDirectory(photoDir);
        ctrl.openFolderPhoto(0);
        QVERIFY(waitSettled(ctrl));
        lp->setVisibleMasterRecipeIds({r0, r1});
        lp->setVisibleBundledLookIds({b0, b1});

        const uint64_t dispatchesBeforeBatch = lp->renderDispatchCount();
        bool renderedDuringBatch = false;
        connect(ctrl.workflow(), &WorkflowController::batchExportChanged, &ctrl, [&] {
            if (ctrl.workflow()->batchExportRunning() &&
                (lp->renderDispatchCount() > dispatchesBeforeBatch || lp->isRunning())) {
                renderedDuringBatch = true;
            }
        });

        const bool started = ctrl.workflow()->startBatchExport(
            outDir,
            QString(),
            0,
            static_cast<int>(ExportOptions::Format::Tiff16),
            static_cast<int>(SONY2FUJI_EXPORT_COLOR_SRGB),
            92,
            0,
            0,
            0,
            false,
            false
        );
        QVERIFY(started);
        QVERIFY(ctrl.workflow()->batchExportRunning());

        // 批量导出进行中打开外观面板：必须让路（0 派发、不启动小图任务），但挂起等待计时器。
        lp->setPanelVisible(true);
        QCOMPARE(lp->renderDispatchCount(), dispatchesBeforeBatch);
        QCOMPARE(lp->isRunning(), false);
        QCOMPARE(lp->cachedCount(), size_t(0u));
        QCOMPARE(lp->isDebounceActive(), true);

        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.workflow()->batchExportRunning(), 30000);
        QCOMPARE(renderedDuringBatch, false);

        // 批量导出结束后不额外触发交互或滚动，小图自动续算完成并停表。
        QVERIFY(waitLookPreviewsSettled(ctrl, 15000));
        QVERIFY(lp->hasLiveImage(LookPreviewDomain::MasterRecipe, r0));
        QVERIFY(lp->hasLiveImage(LookPreviewDomain::MasterRecipe, r1));
        QVERIFY(lp->hasLiveImage(LookPreviewDomain::BundledLook, b0));
        QVERIFY(lp->hasLiveImage(LookPreviewDomain::BundledLook, b1));
        QCOMPARE(lp->isDebounceActive(), false);

        QTest::qWait(260);
        QCOMPARE(lp->isDebounceActive(), false);
    }

    // 4. Looks/settings.json 为软链接或只读目录/文件时，控制器能正常启动并在内存中自由切换。
    void testSettingsSymlinkAndReadOnlyStartupAndToggle() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        // 4A. 软链接：启动安全回退默认打开，切换不影响软链接指向的外部文件。
        {
            const QString dataDir = tmp.filePath(QStringLiteral("symlink-data"));
            const QString looksDir = QDir(dataDir).filePath(QStringLiteral("Looks"));
            const QString targetFile = tmp.filePath(QStringLiteral("outside-target.json"));
            const QString linkPath = QDir(looksDir).filePath(QStringLiteral("settings.json"));
            QVERIFY(QDir().mkpath(looksDir));

            const QByteArray targetPayload = R"({"version":1,"live_previews":false})";
            {
                QFile tf(targetFile);
                QVERIFY(tf.open(QIODevice::WriteOnly));
                QCOMPARE(tf.write(targetPayload), targetPayload.size());
            }
            QVERIFY(QFile::link(targetFile, linkPath));
            QVERIFY(QFileInfo(linkPath).isSymLink());

            DevelopController ctrl;
            ctrl.setDataDir(dataDir);
            auto* lp = ctrl.lookPreviews();
            QVERIFY(lp != nullptr);
            QCOMPARE(lp->livePreviewsEnabled(), true);

            lp->setLivePreviewsEnabled(false);
            QCOMPARE(lp->livePreviewsEnabled(), false);
            lp->setLivePreviewsEnabled(true);
            QCOMPARE(lp->livePreviewsEnabled(), true);
            QVERIFY(ctrl.errorMessage().isEmpty());

            QVERIFY(QFileInfo(linkPath).isSymLink());
            QFile tfCheck(targetFile);
            QVERIFY(tfCheck.open(QIODevice::ReadOnly));
            QCOMPARE(tfCheck.readAll(), targetPayload);
        }

        // 4B. 只读目录与只读文件：启动正常读入，写入失败时依然可以切换开关且无错误崩溃。
        {
            const QString dataDir = tmp.filePath(QStringLiteral("readonly-data"));
            const QString looksDir = QDir(dataDir).filePath(QStringLiteral("Looks"));
            const QString settingsFile = QDir(looksDir).filePath(QStringLiteral("settings.json"));
            QVERIFY(QDir().mkpath(looksDir));
            {
                QFile sf(settingsFile);
                QVERIFY(sf.open(QIODevice::WriteOnly));
                sf.write(R"({"version":1,"live_previews":false})");
            }

            ReadOnlyGuard guard{looksDir, settingsFile};
            const auto fileRo = QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther;
            const auto dirRo = QFileDevice::ReadOwner | QFileDevice::ExeOwner |
                               QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                               QFileDevice::ReadOther | QFileDevice::ExeOther;
            QVERIFY(QFile::setPermissions(settingsFile, fileRo));
            QVERIFY(QFile::setPermissions(looksDir, dirRo));

            DevelopController ctrl;
            ctrl.setDataDir(dataDir);
            auto* lp = ctrl.lookPreviews();
            QVERIFY(lp != nullptr);
            QCOMPARE(lp->livePreviewsEnabled(), false);

            lp->setLivePreviewsEnabled(true);
            QCOMPARE(lp->livePreviewsEnabled(), true);
            lp->setLivePreviewsEnabled(false);
            QCOMPARE(lp->livePreviewsEnabled(), false);
            QVERIFY(ctrl.errorMessage().isEmpty());
        }
    }
};

QTEST_MAIN(LookPreviewsResumeTests)
#include "look_previews_resume_tests.moc"
