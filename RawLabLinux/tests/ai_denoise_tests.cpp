#include "ai_test_support.h"

#include "Bridge/AiDenoise/AiDenoiseController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/Workflow/AdjustmentTransferBridge.h"

#include <QLocale>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <memory>
#include <optional>

using namespace ai_test;
using rawlab::AiDenoiseController;
using rawlab::AiPrepareResult;
using rawlab::AiReady;
using Phase = AiDenoiseController::Phase;

namespace {

AiPrepareResult prepareFailure(const char* message) {
    return {AiPrepareResult::Status::Failed, QString::fromUtf8(message)};
}

struct Editor {
    QTemporaryDir data;
    std::shared_ptr<FakeAiCore> core = std::make_shared<FakeAiCore>();
    ModelPackage package;
    int debounceMs = 20;
    rawlab::DevelopController controller;

    Editor() {
        qputenv("XDG_CACHE_HOME", data.filePath(QStringLiteral("cache")).toUtf8());
        controller.setDataDir(data.path());
        controller.setGpuMode(SONY2FUJI_GPU_OFF);
        controller.setPreviewLongEdge(128);
        controller.setAutoSaveTimerEnabled(false);
        applyServices(QStringLiteral("https://example.invalid/test-models.tar.gz"));
    }

    AiDenoiseController& ai() { return *controller.ai(); }
    QString modelDirectory() const {
        return data.filePath(QStringLiteral("AI/DualDn/")) + sha256(package.member("manifest.json"));
    }

    void applyServices(const QString& url, const QString& overrideDirectory = {}) {
        rawlab::AiDenoiseServices services;
        services.core = core;
        services.descriptor = package.descriptor(url);
        services.overrideDirectory = overrideDirectory;
        services.download.allowLoopbackHttp = true;
        services.debounceMs = debounceMs;
        ai().setServices(services);
    }

    void installModel() {
        QVERIFY(installPackage(package, modelDirectory()));
        applyServices(QStringLiteral("https://example.invalid/test-models.tar.gz"));
    }

    void open(const char* name = "bayer-demosaic.dng") {
        controller.openFile(fixture(name));
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u && !controller.busy(), 15000);
    }

    // 为照片存一份已启用 AI 的编辑记录，模拟以前处理过的照片。
    void saveEditWithAi(const QString& path, uint32_t x3fMode = SONY2FUJI_X3F_LEGACY, float exposureEv = 0.0f) {
        rawlab::EditStoreBridge store;
        store.setDataDir(data.path());
        rawlab::DarkroomState state;
        state.params.aiDenoiseEnabled = true;
        state.params.x3fMode = x3fMode;
        state.params.exposureEv = exposureEv;
        QString error;
        QVERIFY2(store.savePhotoEdit(path, state, false, &error), qPrintable(error));
    }

    rawlab::DarkroomState savedState(const QString& path) {
        rawlab::EditStoreBridge store;
        store.setDataDir(data.path());
        rawlab::DarkroomState state;
        (void)store.loadPhotoEdit(path, rawlab::CatalogRepository{}, state);
        return state;
    }
};

}  // namespace

class AiDenoiseTests : public QObject {
    Q_OBJECT

private slots:
    void init() { QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China)); }

    void stateMachineIgnoresEventsThatNoLongerApply() {
        namespace ev = rawlab::ai_event;
        using namespace rawlab;
        AiDenoiseState state = AiProbing{};
        const auto send = [&state](const AiDenoiseEvent& event) { state = reduceAiDenoiseState(state, event); };

        send(ev::PrepareStarted{});
        QVERIFY(std::holds_alternative<AiProbing>(state));
        send(ev::Probed{true, true, false, {}});
        QVERIFY(std::holds_alternative<AiNoModel>(state));
        send(ev::PrepareStarted{});
        QVERIFY(std::holds_alternative<AiNoModel>(state));

        send(ev::InstallStarted{true, 100u});
        send(ev::DownloadProgress{40u, 100u});
        QCOMPARE(std::get<AiDownloading>(state).completed, uint64_t{40});
        send(ev::Probed{true, true, false, {}});
        QVERIFY(std::holds_alternative<AiDownloading>(state));
        send(ev::ArchiveVerifying{});
        send(ev::DownloadProgress{100u, 100u});
        QVERIFY(std::holds_alternative<AiVerifying>(state));
        send(ev::PackageInstalling{});
        send(ev::ModelInstalled{});
        QVERIFY(std::holds_alternative<AiReady>(state));

        send(ev::PrepareStarted{});
        send(ev::PrepareProgress{3, 2u, 8u});
        QCOMPARE(std::get<AiPreparing>(state).phase, 3);
        send(ev::ModelMissing{});
        QVERIFY(std::holds_alternative<AiPreparing>(state));
        send(ev::PrepareCancelled{});
        send(ev::PrepareProgress{4, 8u, 8u});
        send(ev::PrepareSucceeded{});
        QCOMPARE(std::get<AiReady>(state).photo, AiReady::Photo::Cancelled);

        send(ev::PrepareStarted{});
        send(ev::PrepareSucceeded{});
        QVERIFY(aiPhotoApplied(state));
        send(ev::PhotoReset{});
        QVERIFY(!aiPhotoApplied(state));
        QVERIFY(aiModelUsable(state));

        state = AiUnavailableBuild{};
        send(ev::InstallStarted{true, 100u});
        send(ev::ModelInstalled{});
        QVERIFY(std::holds_alternative<AiUnavailableBuild>(state));
    }

    void fieldsPersistWithTheSameKeysAsMac() {
        QTemporaryDir dir;
        const QString photo = fixture("bayer-demosaic.dng");
        const rawlab::CatalogRepository catalog;
        rawlab::EditStoreBridge store;
        store.setDataDir(dir.path());

        rawlab::DarkroomState state;
        state.params.aiDenoiseEnabled = true;
        state.params.aiDenoiseStrength = 68.0f;
        state.params.aiDenoiseQuality = true;
        state.preservedSettings.insert(QStringLiteral("hdrCameraAI"), QJsonObject{{QStringLiteral("enabled"), true}});
        QString error;
        QVERIFY2(store.savePhotoEdit(photo, state, false, &error), qPrintable(error));

        rawlab::DarkroomState loaded;
        QVERIFY(store.loadPhotoEdit(photo, catalog, loaded));
        QVERIFY(loaded.params.aiDenoiseEnabled);
        QCOMPARE(loaded.params.aiDenoiseStrength, 68.0f);
        QVERIFY(loaded.params.aiDenoiseQuality);
        QJsonObject settings = loaded.preservedSettings;
        QCOMPARE(settings.value(QStringLiteral("aiDenoiseEnabled")), QJsonValue(true));
        QCOMPARE(settings.value(QStringLiteral("aiDenoiseBlend")).toDouble(), 68.0);
        QCOMPARE(settings.value(QStringLiteral("aiDenoiseMode")), QJsonValue(QStringLiteral("quality")));
        QVERIFY(settings.contains(QStringLiteral("hdrCameraAI")));

        // 默认的强度和模式不写键，与 Mac 的记录一致；别的客户端写的字段继续保留。
        loaded.params.aiDenoiseStrength = 100.0f;
        loaded.params.aiDenoiseQuality = false;
        QVERIFY(store.savePhotoEdit(photo, loaded, false, &error));
        rawlab::DarkroomState again;
        QVERIFY(store.loadPhotoEdit(photo, catalog, again));
        settings = again.preservedSettings;
        QCOMPARE(settings.value(QStringLiteral("aiDenoiseEnabled")), QJsonValue(true));
        QVERIFY(!settings.contains(QStringLiteral("aiDenoiseBlend")));
        QVERIFY(!settings.contains(QStringLiteral("aiDenoiseMode")));
        QVERIFY(settings.contains(QStringLiteral("hdrCameraAI")));
    }

    void onlySessionRecipesCarryAiFields() {
        const rawlab::CatalogRepository catalog;
        rawlab::DarkroomState state;
        state.params.aiDenoiseEnabled = true;
        state.params.aiDenoiseStrength = 40.0f;
        state.params.aiDenoiseQuality = true;
        const QString photo = fixture("bayer-demosaic.dng");
        const auto denoiseOf = [](const std::string& json) {
            return QJsonDocument::fromJson(QByteArray::fromStdString(json)).object()
                .value(QStringLiteral("edits")).toObject().value(QStringLiteral("denoise")).toObject();
        };

        const QJsonObject session = denoiseOf(rawlab::buildSessionEditStateJson(state, catalog, false, photo));
        QVERIFY(std::abs(session.value(QStringLiteral("ai_denoise_blend")).toDouble() - 0.4) < 1e-6);
        QCOMPARE(session.value(QStringLiteral("ai_denoise_mode")).toString(), QStringLiteral("quality"));
        const QJsonObject portable = denoiseOf(rawlab::buildCanonicalEditStateJson(state, catalog, false, photo));
        QVERIFY(!portable.contains(QStringLiteral("ai_denoise_blend")));
        QVERIFY(!portable.contains(QStringLiteral("ai_denoise_mode")));

        // 两种提交方式都要被真实核心接受，并且强度变化能走增量提交。
        sony2fuji_session* session0 = nullptr;
        QCOMPARE(sony2fuji_session_create(&session0), SONY2FUJI_STATUS_OK);
        const auto guard = qScopeGuard([session0] { sony2fuji_session_destroy(session0); });
        const std::string json = rawlab::buildSessionEditStateJson(state, catalog, false, photo);
        QCOMPARE(sony2fuji_apply_params_json(session0, json.c_str()), SONY2FUJI_STATUS_OK);
        rawlab::SessionCommitTracker tracker;
        QCOMPARE(tracker.commit(session0, state.params), SONY2FUJI_STATUS_OK);
        state.params.aiDenoiseStrength = 55.0f;
        QCOMPARE(tracker.commit(session0, state.params), SONY2FUJI_STATUS_OK);
        QCOMPARE(tracker.incrementalPatchCount(), uint64_t{1});
        QVERIFY(rawlab::encodeIncrementalPatch(rawlab::SdrDevelopParams{}, state.params).size() >
                rawlab::encodeIncrementalPatch(rawlab::SdrDevelopParams{}, rawlab::SdrDevelopParams{}).size());
    }

    void buildWithoutAiSaysSoAndOffersNoDownload() {
        Editor editor;
        editor.core->capability = {};
        editor.open();
        editor.ai().activate();
        QTRY_COMPARE(editor.ai().phase(), Phase::UnavailableBuild);
        QCOMPARE(editor.ai().photoStatusText(), QStringLiteral("此版本未包含 AI 降噪功能。"));
        QVERIFY(!editor.ai().canInstall());
        QVERIFY(!editor.ai().canStart());
        editor.ai().downloadModel();
        editor.ai().setEnabled(true);
        QCOMPARE(editor.ai().phase(), Phase::UnavailableBuild);
        QVERIFY(!editor.ai().requested());
    }

    void missingHardwareExplainsWhy() {
        Editor editor;
        editor.core->capability.hardware = false;
        editor.core->capability.inventory.devices[0].available = false;
        editor.core->capability.inventory.devices[0].error = QStringLiteral("hide lavapipe and try again");
        editor.ai().activate();
        QTRY_COMPARE(editor.ai().phase(), Phase::NoHardware);
        QCOMPARE(editor.ai().modelStatusText(), QStringLiteral("AI 降噪需要支持 Vulkan 的硬件显卡。"));
        QVERIFY(editor.ai().detailText().contains(QStringLiteral("hide lavapipe and try again")));
        QVERIFY(!editor.ai().canInstall());
        QCOMPARE(editor.ai().devices().at(0).toMap().value(QStringLiteral("available")).toBool(), false);
        const QVariantMap device = editor.ai().devices().at(1).toMap();
        QCOMPARE(device.value(QStringLiteral("available")).toBool(), false);
        QCOMPARE(device.value(QStringLiteral("error")).toString(), QStringLiteral("hide lavapipe and try again"));
    }

    void openingThePanelRetriesAMissingGpuButRenderingDoesNot() {
        Editor editor;
        editor.installModel();
        editor.core->capability.hardware = false;
        const QString photo = fixture("bayer-demosaic.dng");
        editor.saveEditWithAi(photo);
        editor.controller.openFile(photo);
        QTRY_COMPARE(editor.ai().phase(), Phase::NoHardware);
        for (const double ev : {0.1, 0.2, 0.3}) {
            editor.controller.setExposureEv(ev);
            QTest::qWait(60);
        }
        QCOMPARE(editor.core->probes.load(), 1);

        editor.core->capability.hardware = true;
        editor.ai().activate();
        QTRY_COMPARE(editor.core->requests().size(), size_t{1});
        QCOMPARE(editor.core->probes.load(), 2);
        editor.ai().activate();
        QTest::qWait(60);
        QCOMPARE(editor.core->probes.load(), 2);
    }

    void probingIsLazyAndOffTheUiThread() {
        class ThreadProbe final : public rawlab::AiDenoiseCore {
        public:
            std::atomic<QThread*> thread{nullptr};
            rawlab::AiCapability probe() override {
                thread = QThread::currentThread();
                return {};
            }
            AiPrepareResult prepare(const rawlab::AiPrepareRequest&, const rawlab::AiPrepareProgress&) override { return {}; }
        };
        Editor editor;
        const auto core = std::make_shared<ThreadProbe>();
        rawlab::AiDenoiseServices services;
        services.core = core;
        editor.ai().setServices(services);
        editor.open();
        QVERIFY(core->thread.load() == nullptr);
        editor.ai().activate();
        QTRY_COMPARE(editor.ai().phase(), Phase::UnavailableBuild);
        QVERIFY(core->thread.load() != nullptr);
        QVERIFY(core->thread.load() != QThread::currentThread());
    }

    void modelCanBeDownloadedCancelledAndRemoved() {
        Editor editor;
        LoopbackServer stalled({200, editor.package.archive, {}, true, 200});
        LoopbackServer working({200, editor.package.archive});
        editor.applyServices(stalled.url());
        editor.ai().activate();
        QTRY_COMPARE(editor.ai().phase(), Phase::NoModel);
        QVERIFY(editor.ai().modelStatusText().contains(QStringLiteral("尚未下载")));

        editor.ai().downloadModel();
        QCOMPARE(editor.ai().phase(), Phase::Downloading);
        QVERIFY(!editor.ai().canInstall());
        QTRY_VERIFY(editor.ai().progress() > 0.0);
        editor.ai().cancelModelTask();
        QTRY_COMPARE(editor.ai().phase(), Phase::NoModel);
        QCOMPARE(editor.ai().modelStatusText(), QStringLiteral("已取消下载 AI 降噪模型。"));

        editor.applyServices(working.url());
        QTRY_COMPARE(editor.ai().phase(), Phase::NoModel);
        editor.ai().downloadModel();
        QTRY_COMPARE(editor.ai().phase(), Phase::Ready);
        QVERIFY(QFile::exists(editor.modelDirectory() + QStringLiteral("/raw.onnx")));
        QVERIFY(editor.ai().licenses().at(2).toMap().value(QStringLiteral("text")).toString().startsWith(QStringLiteral("DualDn license text")));

        QVERIFY(editor.ai().canRemove());
        editor.ai().removeModel();
        QVERIFY(!editor.ai().canRemove());
        QTRY_COMPARE(editor.ai().phase(), Phase::NoModel);
        QVERIFY(!QFile::exists(editor.modelDirectory()));
    }

    void failedInstallShowsAReasonAndCanRetry() {
        Editor editor;
        LoopbackServer missing({404});
        editor.applyServices(missing.url());
        editor.ai().activate();
        QTRY_COMPARE(editor.ai().phase(), Phase::NoModel);
        editor.ai().downloadModel();
        QTRY_COMPARE(editor.ai().phase(), Phase::Failed);
        QVERIFY(editor.ai().modelStatusText().contains(QStringLiteral("HTTP 404")));
        QVERIFY(editor.ai().canInstall());

        const QString wrong = editor.data.filePath(QStringLiteral("wrong.tar.gz"));
        const QString good = editor.data.filePath(QStringLiteral("good.tar.gz"));
        QVERIFY(writeFile(wrong, "not a model"));
        QVERIFY(writeFile(good, editor.package.archive));
        editor.ai().importModel(QUrl::fromLocalFile(wrong));
        QTRY_VERIFY(editor.ai().phase() == Phase::Failed && editor.ai().modelStatusText().contains(QStringLiteral("test-models.tar.gz")));
        editor.ai().importModel(QUrl::fromLocalFile(good));
        QTRY_COMPARE(editor.ai().phase(), Phase::Ready);
    }

    void overrideDirectoryIsUsedAndCannotBeRemoved() {
        Editor editor;
        editor.applyServices(QStringLiteral("https://example.invalid/x"), QStringLiteral("/opt/models"));
        editor.open();
        editor.ai().activate();
        QTRY_COMPARE(editor.ai().phase(), Phase::Ready);
        QVERIFY(!editor.ai().canRemove());
        editor.ai().setEnabled(true);
        QTRY_COMPARE(editor.core->requests().size(), size_t{1});
        QCOMPARE(editor.core->requests()[0].session.modelDirectory, std::string("/opt/models"));
    }

    void enablingPreparesFirstAndWritesTheSwitchOnlyAfterSuccess() {
        Editor editor;
        editor.installModel();
        HeldPrepare held;
        held.install(*editor.core);
        editor.open();
        editor.ai().activate();
        QTRY_VERIFY(editor.ai().canStart());

        editor.ai().setEnabled(true);
        QTRY_COMPARE(editor.ai().phase(), Phase::Preparing);
        QTRY_VERIFY(editor.ai().photoStatusText().contains(QStringLiteral("3/8")));
        QVERIFY(editor.ai().requested());
        QVERIFY(!editor.controller.darkroomState().params.aiDenoiseEnabled);
        // 首次处理期间普通预览照常更新，但不能导出，否则会得到没有 AI 的文件。
        QVERIFY(!editor.ai().previewBlocked());
        QVERIFY(editor.ai().blocksOutput());
        const quint64 before = editor.controller.settledEpoch();
        editor.controller.setExposureEv(0.5);
        QTRY_VERIFY_WITH_TIMEOUT(editor.controller.settledEpoch() > before, 15000);

        bool appliedSeen = false;
        connect(&editor.ai(), &AiDenoiseController::changed, this, [&] { appliedSeen = appliedSeen || editor.ai().applied(); });
        held.proceed.release();
        QTRY_VERIFY(editor.controller.darkroomState().params.aiDenoiseEnabled);
        QVERIFY(appliedSeen);
        QVERIFY(editor.controller.undoActionText().contains(QStringLiteral("AI 降噪")));

        const auto requests = editor.core->requests();
        QCOMPARE(requests.size(), size_t{1});
        QVERIFY(requests[0].session.enabled);
        QCOMPARE(QString::fromStdString(requests[0].session.modelDirectory), editor.modelDirectory());
        QVERIFY(QString::fromStdString(requests[0].session.cacheDirectory).startsWith(editor.data.path()));
        QCOMPARE(QString::fromStdString(requests[0].photoPath), fixture("bayer-demosaic.dng"));

        editor.controller.undo();
        QVERIFY(!editor.controller.darkroomState().params.aiDenoiseEnabled);
        QVERIFY(!editor.ai().requested());
        QVERIFY(!editor.ai().blocksOutput());
        editor.controller.redo();
        QVERIFY(editor.ai().active());
    }

    void missingAiResultNeverFallsBackToAnOrdinaryFrame() {
        // 替身声称已处理，但真实核心没有可用的显卡或模型：渲染必须失败并停住，不能换成普通画面。
        Editor editor;
        editor.installModel();
        editor.open();
        editor.ai().activate();
        QTRY_VERIFY(editor.ai().canStart());
        const quint64 settled = editor.controller.settledEpoch();
        editor.ai().setEnabled(true);
        QTRY_COMPARE_WITH_TIMEOUT(editor.ai().phase(), Phase::Failed, 15000);
        QVERIFY(editor.ai().active());
        QVERIFY(editor.ai().previewBlocked());
        QVERIFY(!editor.ai().photoStatusText().isEmpty());
        QCOMPARE(editor.controller.settledEpoch(), settled);

        const QString out = editor.data.filePath(QStringLiteral("out.jpg"));
        QSignalSpy exports(&editor.controller, &rawlab::DevelopController::exportFinished);
        editor.controller.startExport(out, 0, 0, 90, 0, 0, 0, false, false);
        QCOMPARE(exports.size(), 1);
        QCOMPARE(exports[0][0].toBool(), false);
        QCOMPARE(exports[0][2].toString(), QStringLiteral("请先完成此照片的 AI 降噪，再预览或导出。"));
        QVERIFY(!QFile::exists(out));

        // 关闭 AI 后恢复普通预览和导出。
        editor.ai().setEnabled(false);
        QTRY_VERIFY_WITH_TIMEOUT(editor.controller.settledEpoch() > settled && !editor.controller.busy(), 15000);
        editor.controller.startExport(out, 0, 0, 90, 0, 0, 0, false, false);
        QTRY_COMPARE_WITH_TIMEOUT(exports.size(), 2, 15000);
        QVERIFY(exports[1][0].toBool());
        QVERIFY(QFile::exists(out));
    }

    void workerRefusesAiPhotosWithoutAModel() {
        // 即使上层漏掉拦截，后台显影也不能把要求 AI 的照片渲染成普通画面。
        std::atomic<int> frames{0};
        std::atomic<int> refusals{0};
        rawlab::DevelopWorker worker([&](std::shared_ptr<const rawlab::RenderedFrame>) { ++frames; }, {});
        worker.setAiFailureCallback([&](uint64_t, uint64_t, bool notReady, const QString&) { if (notReady) ++refusals; });
        const auto render = [&](uint64_t epoch, bool ai) {
            rawlab::DevelopJob job;
            job.photoEpoch = 1u;
            job.paramEpoch = epoch;
            job.photoPath = fixture("bayer-demosaic.dng").toStdString();
            job.params.aiDenoiseEnabled = ai;
            job.previewLongEdge = 128u;
            job.gpuMode = SONY2FUJI_GPU_OFF;
            worker.enqueueRender(std::move(job));
            QVERIFY(worker.waitForIdle(15000));
        };
        render(1u, false);
        QVERIFY(frames.load() > 0);
        const int before = frames.load();
        render(2u, true);
        QCOMPARE(refusals.load(), 1);
        QCOMPARE(frames.load(), before);
    }

    void failedOrCancelledFirstUseKeepsTheOrdinaryPhoto() {
        Editor editor;
        editor.installModel();
        editor.core->onPrepare = [](const auto&, const auto&) { return prepareFailure("GPU out of memory"); };
        editor.open();
        editor.ai().activate();
        QTRY_VERIFY(editor.ai().canStart());
        editor.ai().setEnabled(true);
        QTRY_COMPARE(editor.ai().phase(), Phase::Failed);
        QCOMPARE(editor.ai().photoStatusText(), QStringLiteral("GPU out of memory"));
        QVERIFY(!editor.ai().requested());
        QVERIFY(!editor.controller.darkroomState().params.aiDenoiseEnabled);
        QVERIFY(!editor.ai().blocksOutput());
        QVERIFY(editor.ai().canRetry());

        HeldPrepare held;
        held.install(*editor.core);
        editor.ai().retry();
        QTRY_COMPARE(editor.ai().phase(), Phase::Preparing);
        QTRY_COMPARE(editor.core->requests().size(), size_t{2});
        editor.ai().cancelPrepare();
        QCOMPARE(editor.ai().photoStatusText(), QStringLiteral("AI 降噪已取消。"));
        QVERIFY(!editor.ai().requested());
        QTRY_COMPARE(held.cancelled.load(), 1);
        QVERIFY(!editor.controller.darkroomState().params.aiDenoiseEnabled);
    }

    void onlyInputsThatChangeTheResultRestartProcessing() {
        Editor editor;
        editor.installModel();
        HeldPrepare held;
        held.install(*editor.core);
        editor.open();
        editor.ai().activate();
        QTRY_VERIFY(editor.ai().canStart());
        editor.ai().setEnabled(true);
        QTRY_COMPARE(editor.core->requests().size(), size_t{1});

        editor.controller.setExposureEv(0.8);
        editor.controller.setContrast(0.2);
        QTest::qWait(150);
        QCOMPARE(editor.core->requests().size(), size_t{1});
        QCOMPARE(held.cancelled.load(), 0);

        editor.controller.setWbTempKelvin(4200.0);
        QTRY_COMPARE(editor.core->requests().size(), size_t{2});
        QCOMPARE(held.cancelled.load(), 1);
        const QJsonObject whiteBalance = QJsonDocument::fromJson(QByteArray::fromStdString(editor.core->requests()[1].editStateJson))
            .object().value(QStringLiteral("edits")).toObject().value(QStringLiteral("white_balance")).toObject();
        QVERIFY(QJsonDocument(whiteBalance).toJson().contains("4200"));
        QVERIFY(editor.ai().requested());
        // 模式不变、只改色温，也要重新处理。
        editor.controller.setWbTempKelvin(6100.0);
        QTRY_COMPARE(editor.core->requests().size(), size_t{3});

        editor.ai().setEnabled(false);
        QTRY_COMPARE(held.cancelled.load(), 3);
        QCOMPARE(editor.ai().phase(), Phase::Ready);
    }

    void recipeTintAndStrengthRestartProcessingOnce() {
        // 配方的色调随强度叠加到白平衡，“拍摄时”模式也一样；核心按叠加后的白平衡找结果。
        Editor editor;
        editor.debounceMs = 200;
        editor.installModel();
        HeldPrepare held;
        held.install(*editor.core);
        editor.open();
        editor.ai().activate();
        QTRY_VERIFY(editor.ai().canStart());
        editor.ai().setEnabled(true);
        QTRY_COMPARE(editor.core->requests().size(), size_t{1});
        const auto recipeWhiteBalance = [&editor](size_t index) {
            const QJsonObject recipe = QJsonDocument::fromJson(QByteArray::fromStdString(editor.core->requests()[index].editStateJson))
                .object().value(QStringLiteral("edits")).toObject().value(QStringLiteral("master_recipe")).toObject();
            return qMakePair(recipe.value(QStringLiteral("tint_delta")).toDouble(), recipe.value(QStringLiteral("strength")).toDouble());
        };

        editor.controller.applyMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QCOMPARE(editor.controller.darkroomState().params.wbMode, 0u);
        QVERIFY(editor.controller.darkroomState().hasActiveRecipeOverlay());
        const double expectedTint = editor.controller.darkroomState().recipeOverlay->tint;
        QVERIFY(expectedTint != 0.0);
        QTRY_COMPARE(editor.core->requests().size(), size_t{2});
        QCOMPARE(recipeWhiteBalance(1), qMakePair(expectedTint, 1.0));

        // 拖动期间不处理，停下后只处理一次，并且用的是停下时的强度。
        for (const double strength : {0.9, 0.8, 0.7, 0.6, 0.5}) {
            editor.controller.setLookStrength(strength, true);
            QTest::qWait(10);
        }
        editor.controller.setLookStrength(0.5, false);
        QCOMPARE(editor.core->requests().size(), size_t{2});
        QTRY_COMPARE(editor.core->requests().size(), size_t{3});
        QCOMPARE(recipeWhiteBalance(2), qMakePair(expectedTint, 0.5));
        editor.controller.setExposureEv(0.7);
        QTest::qWait(300);
        QCOMPARE(editor.core->requests().size(), size_t{3});

        // 自定义白平衡加配方：配方的色调叠加在用户基础色调上，取消配方保留基础色调并重新处理。
        editor.controller.setWbTempKelvin(5000.0);
        const float baseTint = editor.controller.darkroomState().params.wbTint;
        QTRY_COMPARE(editor.core->requests().size(), size_t{4});
        editor.controller.setLookStrength(1.0);
        QTRY_COMPARE(editor.core->requests().size(), size_t{5});
        editor.controller.setNeutralLook();
        QCOMPARE(editor.controller.darkroomState().params.wbTint, baseTint);
        QTRY_COMPARE(editor.core->requests().size(), size_t{6});
    }

    void looksThatDoNotChangeWhiteBalanceReuseTheResult() {
        Editor editor;
        editor.installModel();
        HeldPrepare held;
        held.install(*editor.core);
        editor.open();
        editor.ai().activate();
        QTRY_VERIFY(editor.ai().canStart());
        editor.controller.applyMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        editor.controller.setLookStrength(0.0);
        editor.ai().setEnabled(true);
        QTRY_COMPARE(editor.core->requests().size(), size_t{1});
        // 强度为 0 的配方不改白平衡；去掉配方时回填的相机色调也不改。
        editor.controller.setNeutralLook();
        QTest::qWait(150);
        QCOMPARE(editor.core->requests().size(), size_t{1});
    }

    void savedAiPhotoWaitsForTheResultAndStopsAfterFailure() {
        Editor editor;
        editor.installModel();
        const QString photo = fixture("bayer-demosaic.dng");
        editor.saveEditWithAi(photo);
        editor.core->onPrepare = [](const auto&, const auto&) { return prepareFailure("device lost"); };

        editor.controller.openFile(photo);
        QVERIFY(editor.ai().active());
        QVERIFY(editor.ai().previewBlocked());
        QVERIFY(!editor.controller.busy());
        QTRY_COMPARE(editor.ai().phase(), Phase::Failed);
        QCOMPARE(editor.ai().photoStatusText(), QStringLiteral("device lost"));
        QCOMPARE(editor.controller.settledEpoch(), quint64{0});

        // 失败后拖动其他滑杆不会反复启动处理，明确重试才会。
        editor.controller.setExposureEv(0.4);
        editor.controller.setWbTempKelvin(5000.0);
        QTest::qWait(150);
        QCOMPARE(editor.core->requests().size(), size_t{1});
        QVERIFY(editor.ai().canRetry());
        editor.ai().retry();
        QTRY_COMPARE(editor.core->requests().size(), size_t{2});
    }

    void comparingBeforeOnABlockedPhotoStopsBeingBusy() {
        Editor editor;
        editor.installModel();
        const QString photo = fixture("bayer-demosaic.dng");
        editor.saveEditWithAi(photo);
        editor.core->onPrepare = [](const auto&, const auto&) { return prepareFailure("device lost"); };
        editor.controller.openFile(photo);
        QTRY_COMPARE(editor.ai().phase(), Phase::Failed);
        editor.controller.setComparingBefore(true);
        QVERIFY(editor.controller.busy());
        QTRY_VERIFY_WITH_TIMEOUT(!editor.controller.busy(), 15000);
        editor.controller.setComparingBefore(false);
        QVERIFY(!editor.controller.busy());
        QVERIFY(editor.ai().previewBlocked());
    }

    void savedAiPhotoResumesOnceTheModelArrives() {
        Editor editor;
        LoopbackServer server({200, editor.package.archive});
        editor.applyServices(server.url());
        const QString photo = fixture("bayer-demosaic.dng");
        editor.saveEditWithAi(photo);
        editor.controller.openFile(photo);
        QTRY_COMPARE(editor.ai().phase(), Phase::NoModel);
        QVERIFY(editor.ai().previewBlocked());
        QVERIFY(editor.ai().blocksOutput());
        QCOMPARE(editor.core->requests().size(), size_t{0});
        editor.ai().downloadModel();
        QTRY_COMPARE(editor.core->requests().size(), size_t{1});
    }

    void repeatedNotReadyStopsInsteadOfLooping() {
        Editor editor;
        editor.installModel();
        const QString photo = fixture("bayer-demosaic.dng");
        editor.saveEditWithAi(photo);
        HeldPrepare held;
        held.install(*editor.core);
        editor.controller.openFile(photo);
        QTRY_COMPARE(editor.core->requests().size(), size_t{1});
        // 结果刚就绪、渲染还没回来时，模拟核心连续两次报告结果不可用。
        int reports = 0;
        connect(&editor.ai(), &AiDenoiseController::changed, this, [&] {
            if (editor.ai().applied() && reports < 2) {
                ++reports;
                QMetaObject::invokeMethod(this, [&] { editor.ai().onRenderFailure(true, {}); }, Qt::DirectConnection);
            }
        });
        held.proceed.release();
        QTRY_COMPARE(editor.core->requests().size(), size_t{2});
        held.proceed.release();
        QTRY_COMPARE(editor.ai().phase(), Phase::Failed);
        QCOMPARE(editor.ai().photoStatusText(), QStringLiteral("AI 降噪结果连续未就绪，请重试。"));
        QTest::qWait(100);
        QCOMPARE(editor.core->requests().size(), size_t{2});
        disconnect(&editor.ai(), &AiDenoiseController::changed, this, nullptr);
    }

    void rasterPhotosIgnoreAi() {
        Editor editor;
        editor.installModel();
        const QString photo = fixture("golden-raster.png");
        editor.saveEditWithAi(photo);
        editor.open("golden-raster.png");
        editor.ai().activate();
        QTRY_COMPARE(editor.ai().phase(), Phase::Ready);
        QVERIFY(!editor.ai().canStart());
        QVERIFY(!editor.ai().blocksOutput());
        QCOMPARE(editor.ai().photoStatusText(), QStringLiteral("AI 降噪仅支持 RAW 照片。"));
        QCOMPARE(editor.core->requests().size(), size_t{0});
        editor.controller.setExposureEv(0.3);
        QVERIFY(editor.controller.flushPendingSave());
        QVERIFY(editor.savedState(photo).params.aiDenoiseEnabled);
    }

    void deviceChoiceIsSavedAndUnavailableChoiceIsExplained() {
        Editor editor;
        editor.installModel();
        editor.open();
        editor.ai().activate();
        QTRY_COMPARE(editor.ai().phase(), Phase::Ready);
        editor.ai().selectDevice(QStringLiteral("gpu-0"));
        editor.ai().setEnabled(true);
        QTRY_COMPARE(editor.core->requests().size(), size_t{1});
        QCOMPARE(editor.core->requests()[0].session.deviceId, std::string("gpu-0"));
        editor.ai().setEnabled(false);

        editor.core->capability.inventory.devices[0].id = QStringLiteral("gpu-replaced");
        QTRY_VERIFY(editor.ai().canSelectDevice());
        editor.ai().refreshDevices();
        QTRY_COMPARE(editor.core->probes.load(), 2);
        QTRY_VERIFY(!editor.ai().canStart());
        QCOMPARE(editor.ai().selectedDevice(), QStringLiteral("gpu-0"));
        QCOMPARE(editor.ai().photoStatusText(), QStringLiteral("所选 AI 显卡不可用，请重新选择。"));
        editor.ai().selectDevice({});
        QVERIFY(editor.ai().canStart());
    }

    void batchExportFailsAiItemsWithAReason() {
        Editor editor;
        editor.installModel();
        editor.core->onPrepare = [](const rawlab::AiPrepareRequest&, const rawlab::AiPrepareProgress& progress) {
            (void)progress(2, 1u, 4u);
            return prepareFailure("device lost");
        };
        QTemporaryDir photos;
        const QString plain = photos.filePath(QStringLiteral("a_plain.dng"));
        const QString withAi = photos.filePath(QStringLiteral("b_ai.dng"));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), plain));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), withAi));
        editor.saveEditWithAi(withAi);
        editor.controller.openDirectory(photos.path());
        QTRY_VERIFY_WITH_TIMEOUT(editor.controller.settledEpoch() > 0u, 15000);

        rawlab::WorkflowController& workflow = *editor.controller.workflow();
        QStringList messages;
        connect(&workflow, &rawlab::WorkflowController::batchExportChanged, this, [&] {
            for (const QVariant& item : workflow.batchExportItems()) {
                const QString message = item.toMap().value(QStringLiteral("message")).toString();
                if (!message.isEmpty() && !messages.contains(message)) messages.append(message);
            }
        });
        // 导出期间不能换显卡或删除模型，结束后要恢复，界面靠 changed 得知。
        editor.ai().activate();
        QTRY_VERIFY(editor.ai().canSelectDevice());
        QList<bool> selectable;
        connect(&editor.ai(), &AiDenoiseController::changed, this, [&] { selectable.append(editor.ai().canSelectDevice()); });
        const auto run = [&](const QString& out) {
            selectable.clear();
            workflow.selectAllVisible();
            QVERIFY(workflow.startBatchExport(out, {}, 0, 0, 0, 90, 0, 0, 0, false, false));
            QTRY_VERIFY_WITH_TIMEOUT(!workflow.batchExportRunning(), 30000);
            QCOMPARE(workflow.batchExportSucceeded(), 1);
            QCOMPARE(workflow.batchExportFailed(), 1);
            QVERIFY(selectable.contains(false));
            QVERIFY(selectable.last());
            QVERIFY(!workflow.batchExportItems().at(0).toMap().value(QStringLiteral("aiFailed")).toBool());
            QVERIFY(workflow.batchExportItems().at(1).toMap().value(QStringLiteral("aiFailed")).toBool());
            QCOMPARE(QDir(out).entryList(QDir::Files), QStringList{QStringLiteral("a_plain.jpg")});
        };
        run(editor.data.filePath(QStringLiteral("out1")));
        QVERIFY(messages.contains(QStringLiteral("正在处理 RAW 噪声")));
        QVERIFY(messages.contains(QStringLiteral("AI 降噪失败：device lost\n可以打开这张照片，关闭 AI 降噪后再导出。")));

        // 没有模型时同样让该照片失败，并说明缺什么。
        QVERIFY(QDir(editor.modelDirectory()).removeRecursively());
        messages.clear();
        run(editor.data.filePath(QStringLiteral("out2")));
        QVERIFY(messages.join(QLatin1Char('\n')).contains(QStringLiteral("尚未下载 AI 降噪模型")));
        disconnect(&workflow, &rawlab::WorkflowController::batchExportChanged, this, nullptr);
        disconnect(&editor.ai(), &AiDenoiseController::changed, this, nullptr);
    }

    void normalX3fRecordsNeverAskForAi() {
        // 旧记录可能同时存了普通 X3F 模式和 AI 开关，而这个模式不支持 AI。
        Editor editor;
        editor.installModel();
        QTemporaryDir photos;
        const QString dng = photos.filePath(QStringLiteral("a.dng"));
        const QString x3f = photos.filePath(QStringLiteral("b.x3f"));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), dng));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), x3f));
        editor.saveEditWithAi(x3f, SONY2FUJI_X3F_NORMAL);
        editor.controller.openDirectory(photos.path());
        QCOMPARE(QFileInfo(editor.controller.currentPath()).fileName(), QStringLiteral("a.dng"));

        rawlab::WorkflowController& workflow = *editor.controller.workflow();
        workflow.selectAllVisible();
        QVERIFY(workflow.startBatchExport(editor.data.filePath(QStringLiteral("out")), {}, 0, 0, 0, 90, 0, 0, 0, false, false));
        QTRY_VERIFY_WITH_TIMEOUT(!workflow.batchExportRunning(), 30000);
        QCOMPARE(workflow.batchExportItems().size(), 2);
        QVERIFY(!workflow.batchExportItems().at(1).toMap().value(QStringLiteral("aiFailed")).toBool());
        QCOMPARE(editor.core->requests().size(), size_t{0});

        editor.controller.openFile(x3f);
        QCOMPARE(editor.controller.x3fMode(), static_cast<int>(SONY2FUJI_X3F_NORMAL));
        QVERIFY(!editor.ai().active());
        QVERIFY(!editor.ai().previewBlocked());
        // 其他客户端改了同一份记录时，重新读取也要修正。
        editor.saveEditWithAi(x3f, SONY2FUJI_X3F_NORMAL, 0.6f);
        QTRY_VERIFY(std::abs(editor.controller.exposureEv() - 0.6) < 0.01);
        QVERIFY(!editor.ai().active());

        // 模式字段只对 X3F 有意义，其他 RAW 的 AI 开关不受影响。
        editor.saveEditWithAi(dng, SONY2FUJI_X3F_NORMAL);
        editor.controller.openFile(dng);
        QVERIFY(editor.ai().active());
    }

    void pastingKeepsTheTargetsAiChoice() {
        Editor editor;
        QTemporaryDir photos;
        const QString source = photos.filePath(QStringLiteral("a.dng"));
        const QString target = photos.filePath(QStringLiteral("b.dng"));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), source));
        QVERIFY(QFile::copy(fixture("bayer-demosaic.dng"), target));
        editor.saveEditWithAi(target);
        editor.controller.openDirectory(photos.path());
        QTRY_VERIFY_WITH_TIMEOUT(editor.controller.settledEpoch() > 0u, 15000);
        editor.controller.setWaveletEnabled(true);
        editor.controller.setWaveletLuma(33.0);
        editor.controller.setExposureEv(0.7);
        rawlab::WorkflowController& workflow = *editor.controller.workflow();
        QVERIFY2(workflow.copyCurrentAdjustments(workflow.allModulesScope()), qPrintable(workflow.transferStatusMessage()));
        workflow.selectAllVisible();
        QCOMPARE(workflow.syncCurrentToSelectedPhotos(workflow.allModulesScope()), 1);

        const rawlab::DarkroomState state = editor.savedState(target);
        QVERIFY(std::abs(state.params.exposureEv - 0.7f) < 0.02f);
        QVERIFY(state.params.aiDenoiseEnabled);
        QCOMPARE(state.params.waveletDenoise.luma, 0.0f);
    }

    void resettingStopsTheFirstUseToo() {
        Editor editor;
        editor.installModel();
        HeldPrepare held;
        held.install(*editor.core);
        editor.open();
        editor.ai().activate();
        QTRY_VERIFY(editor.ai().canStart());
        int round = 0;
        const auto resetWhilePreparing = [&](auto reset) {
            ++round;
            editor.controller.setWaveletEnabled(true);
            editor.controller.setWaveletLuma(33.0);
            editor.ai().setEnabled(true);
            QTRY_COMPARE(editor.core->requests().size(), static_cast<size_t>(round));
            reset();
            QVERIFY(!editor.ai().requested());
            QTRY_COMPARE(held.cancelled.load(), round);
        };
        resetWhilePreparing([&] { editor.controller.resetDenoise(); });
        resetWhilePreparing([&] { editor.controller.resetAdjustments(); });
    }

    void aiCanBeTurnedOffWhileCropping() {
        Editor editor;
        editor.installModel();
        const QString photo = fixture("bayer-demosaic.dng");
        editor.saveEditWithAi(photo);
        editor.core->onPrepare = [](const auto&, const auto&) { return prepareFailure("device lost"); };
        editor.controller.openFile(photo);
        QTRY_COMPARE(editor.ai().phase(), Phase::Failed);
        editor.controller.setCropToolActive(true);
        QVERIFY(editor.controller.cropToolActive());
        editor.ai().setEnabled(false);
        QVERIFY(!editor.ai().blocksOutput());
    }

    void resetDenoiseAndX3fNormalTurnAiOff() {
        Editor editor;
        const QString photo = fixture("bayer-demosaic.dng");
        editor.saveEditWithAi(photo);
        editor.controller.openFile(photo);
        QVERIFY(editor.controller.denoiseModified());
        editor.controller.resetDenoise();
        QVERIFY(!editor.ai().active());
        QVERIFY(!editor.controller.denoiseModified());
        editor.controller.undo();
        QVERIFY(editor.ai().active());
        editor.controller.setX3fMode(static_cast<int>(SONY2FUJI_X3F_NORMAL));
        QVERIFY(!editor.controller.darkroomState().params.aiDenoiseEnabled);
    }
};

QTEST_MAIN(AiDenoiseTests)
#include "ai_denoise_tests.moc"
