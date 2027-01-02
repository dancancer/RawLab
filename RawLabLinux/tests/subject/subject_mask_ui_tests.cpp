#include "../ai_test_support.h"
#include "subject_test_support.h"

#include "Bridge/AiDenoise/AiExportPreparer.h"

#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QRandomGenerator>
#include <QScopeGuard>

#include <algorithm>

using namespace ai_test;
using namespace subject_test;
using rawlab::SubjectMaskLevel;
using rawlab::SubjectMaskOutcome;
using rawlab::SubjectMaskPhase;

namespace {

bool containsHan(const QString& text) {
    return std::any_of(text.begin(), text.end(), [](QChar ch) { return ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF; });
}

void collectTextItems(QQuickItem* item, QList<QQuickItem*>& out) {
    if (!item || !item->isVisible()) return;
    if (item->property("text").typeId() == QMetaType::QString && !item->property("text").toString().isEmpty()) out.append(item);
    for (QQuickItem* child : item->childItems()) collectTextItems(child, out);
}

rawlab::SubjectMaskServices onlyLevel(SubjectMaskLevel level, const rawlab::AiModelDescriptor& descriptor) {
    rawlab::SubjectMaskServices services;
    services.descriptors[static_cast<size_t>(level)] = descriptor;
    services.download.allowLoopbackHttp = true;
    return services;
}

}  // namespace

// 真实主窗口、真实鼠标点击，核心用替身。设置 RAWLAB_SUBJECT_SCREENSHOT_DIR 时顺带保存截图供人工查看。
class SubjectMaskUiTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        shots_ = qEnvironmentVariable("RAWLAB_SUBJECT_SCREENSHOT_DIR");
        QVERIFY(cache_.isValid());
        qputenv("XDG_CACHE_HOME", cache_.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", cache_.path().toUtf8());
    }
    void init() { useLocale(QStringLiteral("zh_CN")); }

    void clickAddsOneLayerAndSavesIt() {
        SubjectWindow w;
        QVERIFY(w.ready);
        w.ctrl->setAutoSaveTimerEnabled(false);  // 结果要立刻存盘，不能靠定时保存
        w.core->held = true;
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.core->requests().size(), size_t{1});
        QCOMPARE(w.text("subjectProgressText"), QStringLiteral("正在识别主体…"));
        QVERIFY(!w.visible("selectSubjectButton"));
        QVERIFY(w.visible("subjectCancelButton"));
        save(w, "detecting");
        w.core->proceed.release();
        QTRY_COMPARE(w.layers().size(), size_t{1});
        const auto& layer = w.layers()[0];
        QCOMPARE(QString::fromStdString(layer.name), QStringLiteral("主体"));
        QCOMPARE(layer.components.size(), size_t{1});
        QCOMPARE(layer.components[0].kind, rawlab::MaskComponentKind::Raster);
        QVERIFY(layer.enabled && !layer.inverted);
        QCOMPARE(w.lt->selectedLayerIndex(), 0);
        QCOMPARE(w.lt->selectedComponentIndex(), 0);
        QCOMPARE(w.ctrl->undoCount(), 1);
        QVERIFY(w.visible("selectSubjectButton"));
        QTRY_COMPARE(w.stored().layers.size(), size_t{1});
        QCOMPARE(w.stored().layers[0].components[0].raster->json.value(QStringLiteral("source")).toString(),
                 QStringLiteral("birefnet-lite-1024/subject/1;lens=off"));
        QTRY_VERIFY(w.lt->showMaskOverlay());
        save(w, "selected");

        const auto request = w.core->requests()[0];
        QCOMPARE(QString::fromStdString(request.photoPath), w.ctrl->currentPath());
        QCOMPARE(request.limit, SubjectMaskLevel::Fine);
        QVERIFY(request.rasterPhoto);
        QVERIFY(!request.lensDatabasePath.empty());
        QVERIFY(request.deviceId.empty());

        w.ctrl->undo();
        QVERIFY(w.layers().empty());
        w.ctrl->redo();
        QCOMPARE(w.layers().size(), size_t{1});
        QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
    }

    void cancelButtonStopsTheDetection() {
        SubjectWindow w;
        QVERIFY(w.ready);
        w.core->held = true;
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.core->requests().size(), size_t{1});
        QVERIFY(w.click("subjectCancelButton"));
        QVERIFY(w.visible("selectSubjectButton"));
        QTRY_VERIFY(w.core->requests()[0].isCancelled());
        w.core->held = false;
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.layers().size(), size_t{1});
        QTest::qWait(50);
        QCOMPARE(w.layers().size(), size_t{1});
    }

    // 面板开着、蒙版工具却被关掉时，选好的主体也要马上看得到，接着就能画。
    void newLayerIsShownAndCanBePainted_data() {
        QTest::addColumn<bool>("detecting");
        QTest::addColumn<bool>("split");
        QTest::newRow("Esc before the click") << false << false;
        QTest::newRow("Esc while detecting") << true << false;
        QTest::newRow("split view before the click") << false << true;
        QTest::newRow("split view while detecting") << true << true;
    }
    void newLayerIsShownAndCanBePainted() {
        QFETCH(bool, detecting);
        QFETCH(bool, split);
        SubjectWindow w;
        QVERIFY(w.ready);
        const auto select = [&w] {
            w.core->held = true;
            return w.click("selectSubjectButton") && QTest::qWaitFor([&w] { return w.core->requests().size() == 1u; });
        };
        if (detecting) QVERIFY(select());
        for (int i = 0; i < (split ? 2 : 1); ++i) QTest::keyClick(w.window, split ? Qt::Key_Y : Qt::Key_Escape);
        QVERIFY(!w.lt->localMasksToolActive());
        QVERIFY(w.visible("localMasksPanel"));
        if (!detecting) QVERIFY(select());
        w.core->proceed.release();
        QTRY_COMPARE(w.layers().size(), size_t{1});
        QVERIFY(w.lt->localMasksToolActive());
        QTRY_VERIFY(!w.lt->maskOverlayImage().isNull());
        w.press({0.4, 0.5});
        w.move({0.4, 0.5}, {0.6, 0.5});
        w.release({0.6, 0.5});
        QCOMPARE(w.layers()[0].components.size(), size_t{2});
        QCOMPARE(w.layers()[0].components[1].brush.strokes.size(), size_t{1});
    }

    // 识别期间去了别处，结果到了也不能把手里的工具换掉。
    void resultElsewhereKeepsTheTool_data() {
        QTest::addColumn<QString>("group");
        QTest::addColumn<int>("tool");
        QTest::newRow("light") << QStringLiteral("light") << static_cast<int>(rawlab::LocalToolsController::ToolNone);
        QTest::newRow("healing") << QStringLiteral("heal") << static_cast<int>(rawlab::LocalToolsController::ToolSpotHeal);
        QTest::newRow("selection view") << QString() << static_cast<int>(rawlab::LocalToolsController::ToolNone);
    }
    void resultElsewhereKeepsTheTool() {
        QFETCH(QString, group);
        QFETCH(int, tool);
        SubjectWindow w;
        QVERIFY(w.ready);
        w.core->held = true;
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.core->requests().size(), size_t{1});
        if (group.isEmpty()) QTest::keyClick(w.window, Qt::Key_G);
        else if (group == QStringLiteral("heal")) QVERIFY(w.click("spotHealSectionHeader"));
        else QVERIFY(w.click(qPrintable(QStringLiteral("inspectorTab_") + group)));
        QCOMPARE(w.lt->activeTool(), tool);
        w.core->proceed.release();
        QTRY_COMPARE(w.layers().size(), size_t{1});
        QCOMPARE(w.lt->activeTool(), tool);
        if (group.isEmpty()) QTest::keyClick(w.window, Qt::Key_D);
        else if (group == QStringLiteral("heal")) QVERIFY(w.click("localMasksSectionHeader"));
        else QVERIFY(w.click("inspectorTab_local"));
        QVERIFY(w.lt->localMasksToolActive());
        QTRY_VERIFY(!w.lt->maskOverlayImage().isNull());
    }

    // 结果到达时用户正按着鼠标、拖着滑块或开着对话框，都要等他做完，并且各自成一步撤销。
    void resultWaitsForTheUser_data() {
        QTest::addColumn<int>("what");
        QTest::newRow("brush stroke on the photo") << 0;
        QTest::newRow("slider") << 1;
        QTest::newRow("dialog") << 2;
        QTest::newRow("button held still") << 3;
    }
    void resultWaitsForTheUser() {
        QFETCH(int, what);
        SubjectWindow w;
        QVERIFY(w.ready);
        w.lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::Brush));
        QVERIFY(waitForPhoto(*w.ctrl));
        const int steps = w.ctrl->undoCount();
        w.core->held = true;
        QVERIFY(w.click("selectSubjectButton"));
        QObject* dialog = w.window->property("shortcutsDialog").value<QObject*>();
        if (what == 0) {
            w.press({0.2, 0.8});
            w.move({0.2, 0.8}, {0.4, 0.8});
        } else if (what == 1) {
            w.ctrl->setExposureEv(0.5, true);
        } else if (what == 2) {
            QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
            QTRY_VERIFY(w.subject().property("dialogOpen").toBool());
        } else {
            QTest::mousePress(w.window, Qt::LeftButton, {}, SubjectWindow::center(w.item("subjectProgressText")));
        }
        w.core->proceed.release();
        QTRY_VERIFY(w.subject().state().waitingToWrite());
        QTest::qWait(350);
        QCOMPARE(w.layers().size(), size_t{1});
        if (what == 0) {
            w.move({0.4, 0.8}, {0.7, 0.8});
            w.release({0.7, 0.8});
        } else if (what == 1) {
            w.ctrl->setExposureEv(1.0, false);
        } else if (what == 2) {
            QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        } else {
            QTest::mouseRelease(w.window, Qt::LeftButton, {}, SubjectWindow::center(w.item("subjectProgressText")));
        }
        QTRY_COMPARE(w.layers().size(), size_t{2});
        QCOMPARE(w.layers()[1].components[0].kind, rawlab::MaskComponentKind::Raster);
        QCOMPARE(w.ctrl->undoCount(), steps + (what >= 2 ? 1 : 2));
        if (what == 0) {
            QCOMPARE(w.layers()[0].components[0].brush.strokes.size(), size_t{1});
            QVERIFY(w.layers()[0].components[0].brush.strokes[0].points.back().x > 0.65f);
        }
        w.ctrl->undo();
        QCOMPARE(w.layers().size(), size_t{1});
        if (what == 0) QCOMPARE(w.layers()[0].components[0].brush.strokes.size(), size_t{1});
        if (what == 1) QCOMPARE(w.ctrl->exposureEv(), 1.0);
    }

    void buttonIsOffWhileThePhotoIsUsedForSomethingElse() {
        SubjectWindow w;
        QVERIFY(w.ready);
        const auto enabled = [&w] { return w.item("selectSubjectButton")->isEnabled(); };
        QVERIFY(enabled());
        w.ctrl->setComparingBefore(true);
        QTRY_VERIFY(!enabled());
        w.ctrl->setComparingBefore(false);
        QTRY_VERIFY(enabled());
        w.lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::ColorRange));
        w.lt->setRangeEyedropperActive(true);
        QTRY_VERIFY(!enabled());
        w.lt->setRangeEyedropperActive(false);
        QTRY_VERIFY(enabled());
        w.ctrl->setCropToolActive(true);
        QVERIFY(!w.subject().canSelect());
        w.ctrl->setCropToolActive(false);
        QTRY_VERIFY(w.subject().canSelect());
        for (int i = 0; i < 16; ++i) w.lt->addLayerWithComponent(0);
        QTRY_VERIFY(!enabled());
    }

    void buttonIsOffInSplitViewAndDuringExports() {
        SubjectWindow w;
        QVERIFY(w.ready);
        const auto enabled = [&w] { return w.item("selectSubjectButton")->isEnabled(); };
        w.ctrl->loupe()->setSplitCompareActive(true);
        QVERIFY(!enabled());
        w.ctrl->loupe()->setSplitCompareActive(false);
        QTRY_VERIFY(enabled());
        w.ctrl->startExport(w.tmp.filePath(QStringLiteral("one.jpg")), 0, 0, 90, 0, 0, 0, false, false);
        QVERIFY(w.ctrl->exporting());
        QVERIFY(!enabled());
        QTRY_VERIFY_WITH_TIMEOUT(enabled(), 15000);
        QVERIFY(w.ctrl->workflow()->startBatchExport(
            w.tmp.filePath(QStringLiteral("out")), QStringLiteral("all"), 0, 0, 0, 90, 0, 0, 0, false, false));
        QVERIFY(!enabled());
        QTRY_VERIFY_WITH_TIMEOUT(enabled(), 15000);
    }

    // 蒙版数据超过上限时说明原因，什么都不改。
    void fullMaskDataIsExplained() {
        SubjectWindow w;
        QVERIFY(w.ready);
        const auto large = subjectMask(2048, 2048);
        w.core->onDetect = [large](const rawlab::SubjectMaskRequest&) {
            auto found = detection(SubjectMaskOutcome::Ok);
            found.raster = large;
            return found;
        };
        while (w.lt->addSubjectLayer(large)) QVERIFY(w.layers().size() < rawlab::kLocalMaskMaxLayers);
        const auto before = w.lt->maskStack();
        const int steps = w.ctrl->undoCount();
        QTRY_VERIFY(w.subject().canSelect());
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.text("subjectNoticeText"), QStringLiteral("蒙版数据已达上限，请先删除不用的蒙版。"));
        QVERIFY(w.lt->maskStack() == before);
        QCOMPARE(w.ctrl->undoCount(), steps);
    }

    // 裁剪时到达的结果等裁剪结束再写入。
    void resultWaitsForTheCrop() {
        SubjectWindow w;
        QVERIFY(w.ready);
        w.core->held = true;
        QVERIFY(w.click("selectSubjectButton"));
        w.ctrl->setCropToolActive(true);
        w.core->proceed.release();
        QTRY_VERIFY(w.subject().state().waitingToWrite());
        QTest::qWait(250);
        QVERIFY(w.layers().empty());
        w.ctrl->setCropToolActive(false);
        QTRY_COMPARE(w.layers().size(), size_t{1});
    }

    void changedLensDropsTheResult() {
        SubjectWindow w;
        QVERIFY(w.ready);
        w.ctrl->openFile(QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/bayer-demosaic.dng"));
        QVERIFY(waitForPhoto(*w.ctrl));
        w.core->held = true;
        QTRY_VERIFY(w.subject().canSelect());
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.core->requests().size(), size_t{1});
        QVERIFY(!w.core->requests()[0].rasterPhoto);
        w.ctrl->setLensAutoCrop(!w.ctrl->darkroomState().params.lensCorrection.autoCrop);
        w.ctrl->setLensDistortion(!w.ctrl->darkroomState().params.lensCorrection.distortion);
        w.core->proceed.release();
        QTRY_COMPARE(w.text("subjectNoticeText"), QStringLiteral("照片设置已变化，请重新选择主体。"));
        QVERIFY(w.layers().empty());
        // 重新选择后，蒙版带上现在的镜头标记；再改镜头又提醒。
        w.core->held = false;
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.layers().size(), size_t{1});
        QVERIFY(!w.visible("subjectNoticeText"));
        w.ctrl->setLensDistortion(!w.ctrl->darkroomState().params.lensCorrection.distortion);
        QTRY_COMPARE(w.text("subjectNoticeText"), QStringLiteral("照片设置已变化，请重新选择主体。"));
        save(w, "outdated");
        w.ctrl->undo();
        QTRY_VERIFY(!w.visible("subjectNoticeText"));
    }

    void anotherPhotoDropsTheResult() {
        SubjectWindow w;
        QVERIFY(w.ready);
        w.core->held = true;
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.core->requests().size(), size_t{1});
        w.ctrl->openFile(createPhoto(w.tmp.filePath(QStringLiteral("other.png")), {300, 200}));
        QTRY_VERIFY(w.core->requests()[0].isCancelled());
        w.core->held = false;
        QVERIFY(waitForPhoto(*w.ctrl));
        QTest::qWait(100);
        QVERIFY(w.layers().empty());
        QTRY_VERIFY(w.visible("selectSubjectButton"));
    }

    // 下载、取消、接着下载，装好后自动识别；模型占用的空间可以在模型对话框里删掉。
    void downloadsTheModelOnFirstUse() {
        // 几 MB 压不小的内容，进度才看得出来。
        QByteArray noise(3'000'000, Qt::Uninitialized);
        QRandomGenerator(1u).generate(reinterpret_cast<quint32*>(noise.data()), reinterpret_cast<quint32*>(noise.data() + noise.size()));
        ModelPackage package("v1", "subject-mask-webgpu-768");
        package.members.back().data = noise;
        package.archive = gzip(tarStream(package.members));
        constexpr qsizetype kPart = 1'600'000;
        LoopbackServer slow({200, package.archive, {}, true, kPart, false, true});
        SubjectWindow w(onlyLevel(SubjectMaskLevel::Balanced, package.descriptor(slow.url())));
        QVERIFY(w.ready);
        w.core->onDetect = [](const rawlab::SubjectMaskRequest& request) {
            return request.modelDirectories[1].empty() ? detection(SubjectMaskOutcome::ModelMissing, SubjectMaskLevel::Balanced)
                                                       : detection(SubjectMaskOutcome::Ok, SubjectMaskLevel::Balanced);
        };
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_VERIFY(w.visible("subjectDownloadButton"));
        QVERIFY(w.text("subjectProgressText").startsWith(QStringLiteral("可用内存不够。请关掉一些应用后再试。\n使用「选择主体」要先下载识别模型，约 ")));
        save(w, "needs-model");
        QVERIFY(w.click("subjectDownloadButton"));
        QTRY_COMPARE(w.subject().state().phase(), SubjectMaskPhase::Downloading);
        QTRY_COMPARE(w.text("subjectProgressText"), QStringLiteral("正在下载识别模型… 2 / 3 MB"));
        save(w, "downloading");
        QVERIFY(w.click("subjectCancelButton"));
        QTRY_VERIFY(w.visible("selectSubjectButton"));
        QTRY_VERIFY(w.subject().canRemoveModels());
        QCOMPARE(partSizes(w), QList<qint64>{kPart});

        LoopbackServer fast({200, package.archive, {}, true, -1, false, true});
        auto services = onlyLevel(SubjectMaskLevel::Balanced, package.descriptor(fast.url()));
        services.core = w.core;
        w.subject().setServices(services);
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_VERIFY(w.visible("subjectDownloadButton"));
        QVERIFY(w.click("subjectDownloadButton"));
        QTRY_COMPARE(w.layers().size(), size_t{1});
        QVERIFY(fast.lastRequest().toLower().contains("range: bytes=1600000-"));
        QCOMPARE(w.core->requests().back().limit, SubjectMaskLevel::Balanced);

        QObject* dialog = w.window->property("aiModelDialog").value<QObject*>();
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(w.visible("subjectModelSection"));
        QTRY_VERIFY(w.item("subjectModelRemoveButton")->isEnabled());
        QCOMPARE(w.text("subjectModelStatus"), w.subject().modelsText());
        QVERIFY(QMetaObject::invokeMethod(w.item("subjectModelRemoveButton"), "clicked"));
        QTRY_VERIFY(w.visible("subjectModelRemoveConfirm"));
        save(w, "models");
        QVERIFY(QMetaObject::invokeMethod(w.item("subjectModelRemoveConfirmButton"), "clicked"));
        QTRY_VERIFY(!w.visible("subjectModelSection"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_VERIFY(w.visible("subjectDownloadButton"));
        QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
    }

    void failuresAreShown_data() {
        QTest::addColumn<QString>("locale");
        for (const char* locale : {"zh_CN", "en_US", "de_DE", "fr_FR", "ja_JP", "es_ES"}) QTest::newRow(locale) << QString::fromLatin1(locale);
    }
    void failuresAreShown() {
        QFETCH(QString, locale);
        useLocale(locale);
        const ModelPackage package("v1", "subject-mask-webgpu-768");
        SubjectWindow w(onlyLevel(SubjectMaskLevel::Balanced, package.descriptor()));
        QVERIFY(w.ready);
        // 不支持放在最后：之后按钮一直不可用。
        const std::pair<const char*, SubjectMaskOutcome> outcomes[] = {
            {"no-subject", SubjectMaskOutcome::NoSubject}, {"device-missing", SubjectMaskOutcome::DeviceMissing},
            {"out-of-memory", SubjectMaskOutcome::OutOfMemory}, {"too-complex", SubjectMaskOutcome::MaskTooLarge},
            {"failed", SubjectMaskOutcome::Failed}, {"needs-model", SubjectMaskOutcome::ModelMissing},
            {"unsupported", SubjectMaskOutcome::Unsupported}};
        QStringList seen;
        for (const auto& [name, outcome] : outcomes) {
            w.core->onDetect = [outcome = outcome](const rawlab::SubjectMaskRequest&) { return detection(outcome, SubjectMaskLevel::Balanced); };
            QVERIFY(w.click("selectSubjectButton"));
            QTRY_VERIFY(w.subject().state().phase() != SubjectMaskPhase::Detecting);
            QVERIFY(w.layers().empty());
            const QString shown = w.text(outcome == SubjectMaskOutcome::ModelMissing ? "subjectProgressText" : "subjectNoticeText");
            QVERIFY(!shown.isEmpty() && !seen.contains(shown));
            seen.append(shown);
            QCOMPARE(w.visible("subjectChooseDeviceButton"), outcome == SubjectMaskOutcome::DeviceMissing);
            w.reveal(w.item("subjectSelectRow"));
            readable(w.item("subjectSelectRow"), locale.left(2));
            save(w, qPrintable(QString::fromLatin1(name) + u'-' + locale.left(2)));
            if (outcome == SubjectMaskOutcome::ModelMissing) QVERIFY(w.click("subjectCancelButton"));
            if (outcome == SubjectMaskOutcome::DeviceMissing) {
                QVERIFY(w.click("subjectChooseDeviceButton"));
                QObject* dialog = w.window->property("aiModelDialog").value<QObject*>();
                QTRY_VERIFY(dialog->property("opened").toBool());
                QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
                QTRY_VERIFY(!dialog->property("visible").toBool());
            }
        }
        QVERIFY(!w.item("selectSubjectButton")->isEnabled());
        QVERIFY2(w.warnings.isEmpty(), w.warnings.isEmpty() ? "" : qPrintable(w.warnings.first().toString()));
    }

    void chosenDeviceIsPassedOn() {
        SubjectWindow w;
        QVERIFY(w.ready);
        QVERIFY(writeFile(rawlab::aiDevicePreferencePath(w.ctrl->dataDir()), "{\"device_id\":\"gpu-7\"}"));
        QVERIFY(w.click("selectSubjectButton"));
        QTRY_COMPARE(w.core->requests().size(), size_t{1});
        QCOMPARE(w.core->requests()[0].deviceId, std::string("gpu-7"));
    }

    // 关窗口时识别还没停下：不能等它做完，也不能再碰已经销毁的东西。
    void closingTheWindowStopsTheDetection() {
        std::shared_ptr<FakeSubjectCore> core;
        {
            SubjectWindow w;
            QVERIFY(w.ready);
            core = w.core;
            core->held = true;
            QVERIFY(w.click("selectSubjectButton"));
            QTRY_COMPARE(core->requests().size(), size_t{1});
        }
        QVERIFY(core->requests()[0].isCancelled());
        QTest::qWait(20);
    }

private:
    static void useLocale(const QString& name) { QLocale::setDefault(QLocale(name)); }

    static QList<qint64> partSizes(const SubjectWindow& w) {
        QList<qint64> sizes;
        const QDir directory(w.ctrl->dataDir() + QStringLiteral("/AI/SubjectMask/subject-mask-webgpu-768"));
        for (const QFileInfo& file : directory.entryInfoList({QStringLiteral("partial-*")}, QDir::Files)) sizes.append(file.size());
        return sizes;
    }

    // 文字都翻译过、没有残留的占位符，也没有被截断或挤出面板。
    static void readable(QQuickItem* area, const QString& language) {
        QList<QQuickItem*> items;
        collectTextItems(area, items);
        QVERIFY(!items.isEmpty());
        for (const QQuickItem* textItem : items) {
            const QString text = textItem->property("text").toString();
            const QByteArray where = text.toUtf8();
            QVERIFY2(language == QStringLiteral("zh") || language == QStringLiteral("ja") || !containsHan(text), where.constData());
            QVERIFY2(!text.contains(QStringLiteral("{0}")) && !text.contains(QStringLiteral("{1}")), where.constData());
            QVERIFY2(!textItem->property("truncated").toBool(), where.constData());
            const qreal left = textItem->mapToItem(area, QPointF(0, 0)).x();
            QVERIFY2(left >= -1.0 && left + textItem->width() <= area->width() + 1.0, where.constData());
        }
    }

    void save(const SubjectWindow& w, const char* name) const {
        if (shots_.isEmpty()) return;
        QTest::qWait(300);
        QVERIFY(w.window->grabWindow().save(QStringLiteral("%1/%2.png").arg(shots_, QString::fromLatin1(name))));
    }

    QString shots_;
    QTemporaryDir cache_;
};

QTEST_MAIN(SubjectMaskUiTests)
#include "subject_mask_ui_tests.moc"
