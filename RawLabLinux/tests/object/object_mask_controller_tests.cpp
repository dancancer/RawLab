#include "../ai_test_support.h"
#include "object_test_support.h"

#include "Bridge/AiDenoise/AiDenoiseController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/ObjectMask/ObjectMaskController.h"
#include "Bridge/SubjectMask/SubjectMaskController.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <unistd.h>

using namespace ai_test;
using object_test::BrightObjectCore;
using rawlab::DevelopController;
using rawlab::ObjectMaskController;
using rawlab::ObjectMaskFailure;
using rawlab::ObjectMaskServices;
using rawlab::ObjectSelectState;

namespace {

bool waitForPhoto(DevelopController& ctrl) {
    return QTest::qWaitFor([&] {
        return !ctrl.busy() && ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.worker().waitForIdle(0);
    }, 20000);
}

struct ControllerRig {
    ControllerRig() {
        Q_ASSERT(tmp.isValid());
        photo = object_test::createBrightPhoto(tmp.filePath(QStringLiteral("photo.png")));
        other = object_test::createBrightPhoto(tmp.filePath(QStringLiteral("other.png")));
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        ctrl.setPreviewLongEdge(256);
        ctrl.openFile(photo);
        ready = waitForPhoto(ctrl);
        ctrl.localTools()->setActiveTool(rawlab::LocalToolsController::ToolLocalMasks);
    }

    ObjectMaskServices makeServices(const std::shared_ptr<BrightObjectCore>& core) const {
        ObjectMaskServices svc;
        svc.core = core;
        svc.descriptorOverridden = true;
        svc.settleDelayMs = 40;
        svc.slowDelayMs = 40;
        svc.writeRetryMs = 30;
        return svc;
    }

    QTemporaryDir tmp;
    QString photo;
    QString other;
    DevelopController ctrl;
    bool ready = false;
};

}  // namespace

class ObjectMaskControllerTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QVERIFY(cache_.isValid());
        qputenv("XDG_CACHE_HOME", cache_.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", cache_.path().toUtf8());
    }

    void lateAnswerAndCancelAndCloseAtEnd() {
        auto core = std::make_shared<BrightObjectCore>();
        {
            ControllerRig rig;
            QVERIFY(rig.ready);
            auto* obj = rig.ctrl.localTools()->object();
            obj->setServices(rig.makeServices(core));

            obj->select();
            QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
            // 互斥：打开选择物体期间「选择主体」不可用
            QVERIFY(!rig.ctrl.localTools()->subject()->canSelect());

            // 迟到结果：框 -> 点甲（卡住）-> 退一步 -> 点乙 -> 放行甲
            obj->drawBox(QRectF(26.0 / 240.0, 16.0 / 160.0, 68.0 / 240.0, 48.0 / 160.0));
            QTRY_VERIFY(obj->state().selection().has_value() && !obj->state().isFinding());

            auto gate = core->hold("select");
            obj->clickAt(0.85, 0.15, std::nullopt);
            QTRY_VERIFY(obj->state().isFinding());
            obj->stepBack();
            obj->clickAt(0.85, 0.85, std::nullopt);
            gate->release();
            QTRY_VERIFY(!obj->state().isFinding() && obj->state().prompt().points.size() == 1u);
            QCOMPARE(obj->state().prompt().points.front().y, 0.85);

            // 取消不改编辑记录
            obj->cancel();
            QVERIFY(!obj->isOpen());
            QVERIFY(rig.ctrl.localTools()->maskStack().layers.empty());
            QVERIFY(rig.ctrl.localTools()->subject()->canSelect());
        }
        // 控制器析构时必须关闭核心会话
        const auto calls = core->calls();
        QVERIFY(!calls.empty() && calls.back() == "close");
    }

    void downloadWhileOpenAndDamagedPackageAndRemove() {
        const ModelPackage pkg("v1", "object-mask-onnx-mixed");
        LoopbackServer server({200, pkg.archive});

        ControllerRig rig;
        QVERIFY(rig.ready);
        auto* obj = rig.ctrl.localTools()->object();
        const QString modelRoot = QDir(rig.ctrl.dataDir()).filePath(QStringLiteral("AI/ObjectMask"));
        rawlab::AiModelDownloadOptions dlOpts;
        dlOpts.allowLoopbackHttp = true;
        auto model = std::make_shared<rawlab::ObjectMaskModel>(modelRoot, pkg.descriptor(server.url()), dlOpts);

        auto core = std::make_shared<BrightObjectCore>();
        core->onCheckReady = [model](const std::string&) {
            const auto r = model->resolveVerified();
            if (r.status == rawlab::ObjectMaskModel::Status::Ready) {
                return rawlab::ObjectMaskReady{std::nullopt, r.directory, false};
            }
            return rawlab::ObjectMaskReady{ObjectMaskFailure::ModelMissing, {}, r.status == rawlab::ObjectMaskModel::Status::Damaged};
        };

        ObjectMaskServices svc = rig.makeServices(core);
        svc.descriptor = pkg.descriptor(server.url());
        svc.download = dlOpts;
        obj->setServices(svc);

        // 1. 缺模型：工具保持打开，下载后自动继续到可画框状态
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->needsModel());
        obj->downloadModel();
        QTRY_VERIFY(obj->isOpen() && !obj->needsModel() &&
                    obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        obj->leave();
        QTRY_VERIFY(!obj->isOpen());

        // 2. 损坏权重（全零同尺寸）：再开工具应删掉坏包并保持工具打开显示损坏提示
        const QString pkgDir = QDir(modelRoot).filePath(pkg.descriptor().manifestSha256);
        const QString weightsPath = QDir(pkgDir).filePath(QStringLiteral("model.onnx"));
        QVERIFY(writeFile(weightsPath, QByteArray(QFileInfo(weightsPath).size(), '\0')));
        auto freshModel = std::make_shared<rawlab::ObjectMaskModel>(modelRoot, pkg.descriptor(server.url()), dlOpts);
        core->onCheckReady = [freshModel](const std::string&) {
            const auto r = freshModel->resolveVerified();
            if (r.status == rawlab::ObjectMaskModel::Status::Ready) {
                return rawlab::ObjectMaskReady{std::nullopt, r.directory, false};
            }
            return rawlab::ObjectMaskReady{ObjectMaskFailure::ModelMissing, {}, r.status == rawlab::ObjectMaskModel::Status::Damaged};
        };
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->needsModel());
        QVERIFY(!QFileInfo::exists(pkgDir));
        QCOMPARE(obj->hintText(), rig.ctrl.trKey(QStringLiteral("下载的文件不完整，已删除。请重新下载。")));
        obj->cancel();

        // 3. 重新下载并在模型管理中删除：先关会话再删文件
        obj->select();
        QTRY_VERIFY(obj->needsModel());
        obj->downloadModel();
        QTRY_VERIFY(!obj->needsModel() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        obj->refreshModels();
        QTRY_VERIFY(obj->canRemoveModels());
        obj->removeModels();
        QTRY_VERIFY(!obj->isOpen() && obj->modelsText().isEmpty());
        QVERIFY(core->calls().back() == "close");
    }

    void deviceMissingAndUnsupportedAndSwitchGpuAndLowMemory() {
        ControllerRig rig;
        QVERIFY(rig.ready);
        auto* obj = rig.ctrl.localTools()->object();
        auto core = std::make_shared<BrightObjectCore>();

        // 1. 缺显卡（C11）：不自动重开，显示缺失文案并可再次尝试
        core->onCheckReady = [](const std::string&) {
            return rawlab::ObjectMaskReady{ObjectMaskFailure::DeviceMissing, {}, false};
        };
        obj->setServices(rig.makeServices(core));
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->deviceMissing());
        QCOMPARE(obj->hintText(), rig.ctrl.trKey(QStringLiteral("所选 AI 显卡不可用，请重新选择。")));
        QCOMPARE(core->calls().size(), size_t{1});  // 不自动重开

        // 2. 修复显卡后画框继续，接着测试低内存与切换 AI 显卡离开
        core->onCheckReady = nullptr;
        obj->clickAt(60.0 / 240.0, 40.0 / 160.0, std::nullopt);
        QTRY_VERIFY(obj->state().selection().has_value());
        obj->handleLowMemory();
        QVERIFY(obj->isOpen() && obj->state().prompt().points.size() == 1u && obj->state().selection().has_value());

        // 切换 AI 显卡必须触发 leave
        emit rig.ctrl.ai()->deviceSelected();
        QVERIFY(!obj->isOpen());

        // 3. 不支持：首次按下才知道，之后记住并灰掉按钮
        core->onCheckReady = [](const std::string&) {
            return rawlab::ObjectMaskReady{ObjectMaskFailure::Unsupported, {}, false};
        };
        obj->select();
        QTRY_VERIFY(!obj->isOpen() && !obj->canSelect());
        QCOMPARE(obj->noticeText(), rig.ctrl.trKey(QStringLiteral("此设备不支持选择物体。")));
    }

    void overlayIgnoresMaskSwitchScalesTo2048AfterRefineAndRestoresOnClose() {
        ControllerRig rig;
        QVERIFY(rig.ready);
        const QString bigPhoto = object_test::createBrightPhoto(rig.tmp.filePath(QStringLiteral("big.png")), {1600, 1200});
        rig.ctrl.setPreviewLongEdge(2048);
        rig.ctrl.openFile(bigPhoto);
        QVERIFY(waitForPhoto(rig.ctrl));
        rig.ctrl.localTools()->setActiveTool(rawlab::LocalToolsController::ToolLocalMasks);
        // 先添加一层普通蒙版并关闭“蒙版叠加”
        rig.ctrl.localTools()->addLayerWithComponent(0);
        rig.ctrl.localTools()->setShowMaskOverlay(false);

        auto core = std::make_shared<BrightObjectCore>();
        auto* obj = rig.ctrl.localTools()->object();
        auto svc = rig.makeServices(core);
        svc.settleDelayMs = 150;
        obj->setServices(svc);

        auto refineGate = core->hold("refine");
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        obj->clickAt(60.0 / 240.0, 40.0 / 160.0, std::nullopt);

        // 精修前：即使蒙版叠加关闭也渲染选区，长边受限于 1024
        QTRY_VERIFY(!obj->overlayImage().isNull());
        QCOMPARE(std::max(obj->overlayImage().width(), obj->overlayImage().height()), 1024);

        // 精修后：长边提升至预览大小（上限 2048）
        const quint64 revBeforeRefine = obj->overlayRevision();
        refineGate->release();
        QTRY_VERIFY(obj->state().selection().has_value() && obj->state().selection()->hasFineEdge);
        QTRY_VERIFY(obj->overlayRevision() > revBeforeRefine);
        QCOMPARE(std::max(obj->overlayImage().width(), obj->overlayImage().height()), 2048);

        // 几何改变（旋转 90 度）自动重求叠加图，宽高互换
        const quint64 revBeforeGeom = obj->overlayRevision();
        rig.ctrl.rotateRight90();
        QTRY_VERIFY(obj->overlayRevision() > revBeforeGeom);
        QCOMPARE(obj->overlayImage().width(), 1536);
        QCOMPARE(obj->overlayImage().height(), 2048);

        // 关闭工具后，按当前蒙版叠加开关恢复普通蒙版叠加
        rig.ctrl.localTools()->setShowMaskOverlay(true);
        obj->cancel();
        QVERIFY(obj->overlayImage().isNull());
        QTRY_VERIFY(!rig.ctrl.localTools()->maskOverlayImage().isNull());
        QCOMPARE(std::max(rig.ctrl.localTools()->maskOverlayImage().width(),
                          rig.ctrl.localTools()->maskOverlayImage().height()), 1024);
    }

    // 13b 回归守卫：写入第一层后触发整图重渲染，同图第二个物体的着色叠加绝不排在 DevelopWorker 后面干等。
    void overlayDoesNotWaitForMainDevelopWorker() {
        ControllerRig rig;
        QVERIFY(rig.ready);
        const QString bigPhoto = object_test::createBrightPhoto(rig.tmp.filePath(QStringLiteral("heavy.png")), {4000, 3000});
        rig.ctrl.setPreviewLongEdge(0);
        rig.ctrl.openFile(bigPhoto);
        QVERIFY(waitForPhoto(rig.ctrl));
        rig.ctrl.setClarity(60.0);
        rig.ctrl.setDehaze(40.0);
        QVERIFY(rig.ctrl.worker().waitForIdle(15000));
        rig.ctrl.localTools()->setActiveTool(rawlab::LocalToolsController::ToolLocalMasks);
        rig.ctrl.localTools()->setShowMaskOverlay(false);

        auto core = std::make_shared<BrightObjectCore>();
        auto* obj = rig.ctrl.localTools()->object();
        auto svc = rig.makeServices(core);
        svc.settleDelayMs = 40;
        obj->setServices(svc);

        // 先选第一个物体并按完成写入图层（会立刻向 DevelopWorker 投递一张 12 MP 全尺寸含蒙版整图重渲染）
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        obj->clickAt(60.0 / 240.0, 40.0 / 160.0, std::nullopt);
        QTRY_VERIFY(obj->state().selection().has_value() && obj->state().selection()->hasFineEdge);
        const uint64_t completedBefore = rig.ctrl.worker().completedCount();
        obj->finish();
        QTRY_COMPARE(rig.ctrl.localTools()->layerCount(), 1);

        // 立刻在同一张照片上选第二个物体：叠加图必须在整图重渲染完成之前到达
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        obj->clickAt(60.0 / 240.0, 40.0 / 160.0, std::nullopt);
        QTRY_VERIFY_WITH_TIMEOUT(!obj->overlayImage().isNull(), 5000);
        QCOMPARE(rig.ctrl.worker().completedCount(), completedBefore);
        // 确认主显影线程当时确实还在渲染那张整图，随后才完成
        QTRY_VERIFY_WITH_TIMEOUT(rig.ctrl.worker().completedCount() > completedBefore, 15000);
    }

    // HEIF 光栅图不再二次解码：直接用已按 irot 转正的尺寸交给叠加线程渲染出选区（覆盖 8-bit 4:2:0 与 10-bit 4:2:2）。
    void heifOverlayUsesOrientedSizeWithoutRedecoding() {
        ControllerRig rig;
        QVERIFY(rig.ready);
        auto core = std::make_shared<BrightObjectCore>();
        auto* obj = rig.ctrl.localTools()->object();
        obj->setServices(rig.makeServices(core));

        for (const char* name : {"heif/chart-420-8bit.heic", "heif/chart-422-10bit.heic"}) {
            const QString heif = fixture(name);
            QVERIFY2(QFileInfo::exists(heif), name);
            rig.ctrl.setPreviewLongEdge(1024);
            rig.ctrl.openFile(heif);
            QVERIFY2(waitForPhoto(rig.ctrl), name);
            rig.ctrl.localTools()->setActiveTool(rawlab::LocalToolsController::ToolLocalMasks);

            const std::vector<uint8_t> px(64 * 48, 255u);
            const auto job = rig.ctrl.localTools()->buildObjectMaskOverlayJob(
                object_test::encodeRaster(px, 64, 48), false, 1u
            );
            QVERIFY2(job.has_value(), name);
            // 存储尺寸 128x96，带 90° 逆时针 irot 后显示尺寸应为 96x128
            QCOMPARE(job->rasterSize, QSize(96, 128));

            obj->select();
            QTRY_VERIFY2(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw), name);
            // (16/96, 16/128) 落在旋转后的左上角 (245, 245, 245) 亮块内
            obj->clickAt(16.0 / 96.0, 16.0 / 128.0, std::nullopt);
            QTRY_VERIFY_WITH_TIMEOUT(!obj->overlayImage().isNull(), 5000);
            const QImage img = obj->overlayImage();
            QVERIFY2(img.width() > 0 && img.height() > img.width(), name);
            const double aspect = static_cast<double>(img.width()) / static_cast<double>(img.height());
            QVERIFY2(std::abs(aspect - (96.0 / 128.0)) < 0.02, name);
            QVERIFY2(qAlpha(img.pixel(img.width() / 6, img.height() / 8)) > 50, name);
            obj->cancel();
        }
    }

    // 模型文件临时不可读时报错失败而不删除模型，恢复后重新尝试可直接进入画框状态。
    void unreadableModelReportsFailedWithoutDeletingAndRecoversOnRetry() {
        const ModelPackage pkg("v1", "object-mask-onnx-mixed");
        LoopbackServer server({200, pkg.archive});

        ControllerRig rig;
        QVERIFY(rig.ready);
        const QString modelRoot = QDir(rig.ctrl.dataDir()).filePath(QStringLiteral("AI/ObjectMask"));
        rawlab::AiModelDownloadOptions dlOpts;
        dlOpts.allowLoopbackHttp = true;
        {
            rawlab::ObjectMaskModel installer(modelRoot, pkg.descriptor(server.url()), dlOpts);
            std::atomic<bool> cancelled{false};
            QVERIFY(!installer.download(cancelled, [](rawlab::AiModelInstallStage, uint64_t, uint64_t) {}));
        }

        const QString pkgDir = QDir(modelRoot).filePath(pkg.descriptor().manifestSha256);
        const QString weightsPath = QDir(pkgDir).filePath(QStringLiteral("model.onnx"));
        const QFileDevice::Permissions origPerms = QFileInfo(weightsPath).permissions();
        const auto restore = qScopeGuard([&] { QFile::setPermissions(weightsPath, origPerms); });

        auto model = std::make_shared<rawlab::ObjectMaskModel>(modelRoot, pkg.descriptor(server.url()), dlOpts);
        auto core = std::make_shared<BrightObjectCore>();
        std::atomic<bool> simulateBusy{false};
        core->onCheckReady = [model, &simulateBusy](const std::string&) {
            if (simulateBusy.load()) {
                return rawlab::ObjectMaskReady{ObjectMaskFailure::Failed, {}, false};
            }
            const auto r = model->resolveVerified();
            switch (r.status) {
                case rawlab::ObjectMaskModel::Status::Ready:
                    return rawlab::ObjectMaskReady{std::nullopt, r.directory, false};
                case rawlab::ObjectMaskModel::Status::OutOfMemory:
                    return rawlab::ObjectMaskReady{ObjectMaskFailure::OutOfMemory, {}, false};
                case rawlab::ObjectMaskModel::Status::Failed:
                    return rawlab::ObjectMaskReady{ObjectMaskFailure::Failed, {}, false};
                case rawlab::ObjectMaskModel::Status::Missing:
                case rawlab::ObjectMaskModel::Status::Damaged:
                    return rawlab::ObjectMaskReady{ObjectMaskFailure::ModelMissing, {},
                                                   r.status == rawlab::ObjectMaskModel::Status::Damaged};
            }
            return rawlab::ObjectMaskReady{ObjectMaskFailure::Failed, {}, false};
        };

        auto* obj = rig.ctrl.localTools()->object();
        obj->setServices(rig.makeServices(core));

        if (::geteuid() != 0) {
            QVERIFY(QFile::setPermissions(weightsPath, QFileDevice::Permissions{}));
        } else {
            simulateBusy.store(true);
        }
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().notice() == ObjectSelectState::Notice::Failed);
        QVERIFY(!obj->needsModel());
        QVERIFY(QFileInfo::exists(pkgDir));
        QVERIFY(QFileInfo::exists(weightsPath));

        if (::geteuid() != 0) {
            QVERIFY(QFile::setPermissions(weightsPath, origPerms));
        } else {
            simulateBusy.store(false);
        }
        obj->cancel();
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        obj->cancel();
    }

    // 工具打开期间切图或关图应直接离开，不能先因 adjustmentsChanged 触发一次多余的 photoChanged -> open。
    void switchingPhotoLeavesWithoutSpuriousOpenOrPictureRender() {
        ControllerRig rig;
        QVERIFY(rig.ready);
        auto core = std::make_shared<BrightObjectCore>();
        std::atomic<int> pictureCalls{0};
        ObjectMaskServices svc = rig.makeServices(core);
        svc.renderPicture = [&](const rawlab::SubjectMaskRequest& req) {
            ++pictureCalls;
            return rawlab::renderSubjectPicture(req);
        };
        auto* obj = rig.ctrl.localTools()->object();
        obj->setServices(svc);

        const auto openCount = [&] {
            int n = 0;
            for (const auto& c : core->calls()) if (c == "open") ++n;
            return n;
        };

        // 1. 切图：已有选区时 openFile 必须在首次 adjustmentsChanged 就直接 leave，绝不进入 PhotoChanged/Open
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        obj->clickAt(60.0 / 240.0, 40.0 / 160.0, std::nullopt);
        QTRY_VERIFY(obj->state().selection().has_value());
        const int opensBefore = openCount();
        const int picsBefore = pictureCalls.load();

        bool sawSpuriousPhotoChanged = false;
        const auto conn = QObject::connect(obj, &ObjectMaskController::changed, obj, [&] {
            if (obj->isOpen() &&
                (obj->state().notice() == ObjectSelectState::Notice::PhotoChanged ||
                 obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Preparing))) {
                sawSpuriousPhotoChanged = true;
            }
        });

        rig.ctrl.openFile(rig.other);
        QVERIFY(waitForPhoto(rig.ctrl));
        QVERIFY(!sawSpuriousPhotoChanged);
        QVERIFY(!obj->isOpen());
        QTRY_VERIFY(!core->calls().empty() && core->calls().back() == "close");
        QCOMPARE(openCount(), opensBefore);
        QCOMPARE(pictureCalls.load(), picsBefore);

        // 2. 关图：同样直接 leave，不触发多余的 PhotoChanged/Open
        QObject::disconnect(conn);
        rig.ctrl.localTools()->setActiveTool(rawlab::LocalToolsController::ToolLocalMasks);
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        obj->clickAt(60.0 / 240.0, 40.0 / 160.0, std::nullopt);
        QTRY_VERIFY(obj->state().selection().has_value());
        const int opensBeforeClear = openCount();
        const int picsBeforeClear = pictureCalls.load();

        bool sawSpuriousOnClear = false;
        const auto connClear = QObject::connect(obj, &ObjectMaskController::changed, obj, [&] {
            if (obj->isOpen() &&
                (obj->state().notice() == ObjectSelectState::Notice::PhotoChanged ||
                 obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Preparing))) {
                sawSpuriousOnClear = true;
            }
        });
        rig.ctrl.clearPhoto();
        QObject::disconnect(connClear);
        QVERIFY(!sawSpuriousOnClear);
        QVERIFY(!obj->isOpen());
        QTRY_VERIFY(!core->calls().empty() && core->calls().back() == "close");
        QCOMPARE(openCount(), opensBeforeClear);
        QCOMPARE(pictureCalls.load(), picsBeforeClear);
    }

    // 设置里切换 AI 显卡时，即使工具已经关闭但保留着会话，也要关掉旧会话；紧接着再开工具必须立刻用新显卡，不与异步写盘竞态。
    void switchingAiDeviceClosesKeptSessionAndUsesNewDeviceImmediately() {
        ControllerRig rig;
        QVERIFY(rig.ready);

        // 预写入旧显卡偏好 gpu-a，并配置两张假显卡
        QVERIFY(QDir().mkpath(rig.ctrl.dataDir()));
        const QString prefPath = QDir(rig.ctrl.dataDir()).filePath(QStringLiteral("ai-denoise.json"));
        QVERIFY(writeFile(prefPath, QJsonDocument(QJsonObject{{QStringLiteral("device_id"), QStringLiteral("gpu-a")}}).toJson()));

        auto aiCore = std::make_shared<FakeAiCore>();
        rawlab::AiDevice devA{QStringLiteral("gpu-a"), QStringLiteral("GPU A"), {}, true};
        rawlab::AiDevice devB{QStringLiteral("gpu-b"), QStringLiteral("GPU B"), {}, true};
        aiCore->capability.inventory.devices = {devA, devB};
        aiCore->capability.inventory.recommendedId = devA.id;
        rawlab::AiDenoiseServices aiSvc;
        aiSvc.core = aiCore;
        rig.ctrl.ai()->setServices(aiSvc);
        rig.ctrl.ai()->activate();
        QTRY_VERIFY(rig.ctrl.ai()->canSelectDevice() && rig.ctrl.ai()->selectedDevice() == QStringLiteral("gpu-a"));

        auto core = std::make_shared<BrightObjectCore>();
        auto* obj = rig.ctrl.localTools()->object();
        obj->setServices(rig.makeServices(core));  // 不覆写 svc.deviceId，走真实读取逻辑

        // 1. 选完一个物体并按完成：工具关闭，但会话保留在 gpu-a
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        QCOMPARE(core->lastDeviceId(), std::string("gpu-a"));
        obj->clickAt(60.0 / 240.0, 40.0 / 160.0, std::nullopt);
        QTRY_VERIFY(obj->state().selection().has_value() && obj->state().selection()->hasFineEdge);
        obj->finish();
        QTRY_VERIFY(!obj->isOpen());
        QTRY_VERIFY(!core->calls().empty() && core->calls().back() == "idle");

        // 2. 切到 gpu-b：留存会话必须立刻关闭；然后把磁盘偏好改回旧值以确定性模拟异步写盘尚未落盘
        rig.ctrl.ai()->selectDevice(QStringLiteral("gpu-b"));
        QTRY_VERIFY(!core->calls().empty() && core->calls().back() == "close");
        QTRY_VERIFY(rawlab::loadAiDevicePreference(prefPath) == QStringLiteral("gpu-b"));
        QVERIFY(writeFile(prefPath, QJsonDocument(QJsonObject{{QStringLiteral("device_id"), QStringLiteral("gpu-a")}}).toJson()));

        // 立刻重新打开工具：即使磁盘仍是 gpu-a，也必须读到内存里的 gpu-b
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        QCOMPARE(core->lastDeviceId(), std::string("gpu-b"));

        // 3. 工具开着时切回自动选择（空字符串）：工具按取消退出；即使磁盘仍是旧值，再开立刻用空字符串
        rig.ctrl.ai()->selectDevice(QString());
        QVERIFY(!obj->isOpen());
        QTRY_VERIFY(!core->calls().empty() && core->calls().back() == "close");
        QTRY_VERIFY(rawlab::loadAiDevicePreference(prefPath).isEmpty());
        QVERIFY(writeFile(prefPath, QJsonDocument(QJsonObject{{QStringLiteral("device_id"), QStringLiteral("gpu-b")}}).toJson()));
        obj->select();
        QTRY_VERIFY(obj->isOpen() && obj->state().hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
        QCOMPARE(core->lastDeviceId(), std::string());
        obj->cancel();
    }

private:
    QTemporaryDir cache_;
};

QTEST_MAIN(ObjectMaskControllerTests)
#include "object_mask_controller_tests.moc"
