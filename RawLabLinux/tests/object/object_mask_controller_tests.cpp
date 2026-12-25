#include "../ai_test_support.h"
#include "object_test_support.h"

#include "Bridge/DevelopController.h"
#include "Bridge/ObjectMask/ObjectMaskController.h"
#include "Bridge/SubjectMask/SubjectMaskController.h"

#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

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

private:
    QTemporaryDir cache_;
};

QTEST_MAIN(ObjectMaskControllerTests)
#include "object_mask_controller_tests.moc"
