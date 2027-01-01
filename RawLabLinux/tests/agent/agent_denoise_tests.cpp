#include "agent_rpc_client.h"

#include "Agent/AgentController.h"
#include "Agent/AgentParameterMapper.h"
#include "Bridge/DevelopController.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <vector>

namespace {

bool near(double a, double b) { return std::abs(a - b) < 1e-3; }

QJsonObject parseObj(const char* rawJson) {
    return QJsonDocument::fromJson(QByteArray(rawJson)).object();
}

}  // namespace

class AgentDenoiseTests : public QObject {
    Q_OBJECT

private slots:
    void testCrossPlatformTableAndPresetSync();
    void testLegacyDenoiseUntouchedAndAllowedInputs();
    void testBlockedWhenAiActivePreparingOrUnsupported();
    void testEndToEndSocketStatePresetAndSingleStepUndo();
};

void AgentDenoiseTests::testCrossPlatformTableAndPresetSync() {
    struct Case {
        const char* name;
        bool initEnabled;
        float initLuma, initChroma, initCoarse;
        const char* mode;
        const char* units;
        const char* changesJson;
        bool expEnabled;
        double expLuma, expChroma, expCoarse;
        QStringList expClamped;
        const char* expPreset;
    };

    // 与 Mac / Windows 完全一致的 12 组表格化用例（一位小数精度）。
    const std::vector<Case> cases = {
        {"abs_luma_auto_enables", false, 0.0f, 46.0f, 50.0f, "absolute", "ui",
         R"({"detail.denoise.luma":12.5})", true, 12.5, 46.0, 50.0, {}, "custom"},
        {"diff_three_sliders", true, 12.5f, 46.0f, 50.0f, "diff", "ui",
         R"({"detail.denoise.luma":7.5,"detail.denoise.chroma":-6.0,"detail.denoise.coarse":10.5})",
         true, 20.0, 40.0, 60.5, {}, "custom"},
        {"protocol_units_clean_preset", true, 20.0f, 40.0f, 60.5f, "absolute", "protocol",
         R"({"detail.denoise.luma":10.0,"detail.denoise.chroma":72.0,"detail.denoise.coarse":100.0})",
         true, 10.0, 72.0, 100.0, {}, "clean"},
        {"light_preset", true, 10.0f, 72.0f, 100.0f, "absolute", "ui",
         R"({"detail.denoise.luma":0.0,"detail.denoise.chroma":10.0,"detail.denoise.coarse":0.0})",
         true, 0.0, 10.0, 0.0, {}, "light"},
        {"detail_preset", true, 0.0f, 10.0f, 0.0f, "absolute", "ui",
         R"({"detail.denoise.luma":0.0,"detail.denoise.chroma":46.0,"detail.denoise.coarse":50.0})",
         true, 0.0, 46.0, 50.0, {}, "detail"},
        {"clamp_out_of_range", false, 0.0f, 46.0f, 50.0f, "absolute", "ui",
         R"({"detail.denoise.luma":135.0,"detail.denoise.chroma":-12.5,"detail.denoise.coarse":101.0})",
         true, 100.0, 0.0, 100.0,
         {QStringLiteral("detail.denoise.chroma"), QStringLiteral("detail.denoise.coarse"), QStringLiteral("detail.denoise.luma")},
         "custom"},
        {"explicit_false_and_luma_order_1", false, 0.0f, 46.0f, 50.0f, "absolute", "ui",
         R"({"detail.denoise.enabled":false,"detail.denoise.luma":30.5})",
         false, 30.5, 46.0, 50.0, {}, "custom"},
        {"explicit_false_and_luma_order_2", false, 0.0f, 46.0f, 50.0f, "absolute", "ui",
         R"({"detail.denoise.luma":30.5,"detail.denoise.enabled":false})",
         false, 30.5, 46.0, 50.0, {}, "custom"},
        {"explicit_true_and_luma", false, 0.0f, 46.0f, 50.0f, "absolute", "ui",
         R"({"detail.denoise.enabled":true,"detail.denoise.luma":18.5})",
         true, 18.5, 46.0, 50.0, {}, "custom"},
        {"replace_preserves_denoise", true, 15.0f, 60.0f, 40.0f, "replace", "ui",
         R"({"light.exposure":0.5})", true, 15.0, 60.0, 40.0, {}, "custom"},
        {"replace_preserves_then_overrides_luma", true, 15.0f, 60.0f, 40.0f, "replace", "ui",
         R"({"light.exposure":0.5,"detail.denoise.luma":28.5})", true, 28.5, 60.0, 40.0, {}, "custom"},
        {"disable_preserves_sliders", true, 15.0f, 60.0f, 40.0f, "absolute", "ui",
         R"({"detail.denoise.enabled":false})", false, 15.0, 60.0, 40.0, {}, "custom"},
    };

    rawlab::CatalogRepository catalog;
    for (const auto& tc : cases) {
        rawlab::DarkroomState state;
        state.params.waveletDenoise.enabled = tc.initEnabled;
        state.params.waveletDenoise.luma = tc.initLuma;
        state.params.waveletDenoise.chroma = tc.initChroma;
        state.params.waveletDenoise.coarse = tc.initCoarse;
        const auto res = rawlab::AgentParameterMapper::applyChanges(
            parseObj(tc.changesJson), state, catalog,
            QString::fromLatin1(tc.mode), QString::fromLatin1(tc.units),
            true, false, std::nullopt, QStringLiteral("win-dn"), nullptr, true, false
        );
        QVERIFY2(state.params.waveletDenoise.enabled == tc.expEnabled, tc.name);
        QVERIFY2(near(state.params.waveletDenoise.luma, tc.expLuma), tc.name);
        QVERIFY2(near(state.params.waveletDenoise.chroma, tc.expChroma), tc.name);
        QVERIFY2(near(state.params.waveletDenoise.coarse, tc.expCoarse), tc.name);
        QVERIFY2(res.clampedFields == tc.expClamped, tc.name);
        QVERIFY2(state.params.waveletDenoise.displayPresetName() == QString::fromLatin1(tc.expPreset), tc.name);

        const QJsonObject snap = rawlab::AgentParameterMapper::snapshotStatePayload(
            state, QStringLiteral("/tmp/a.dng"), QStringLiteral("win-dn"), true, false, {}
        );
        const QJsonObject ui = snap.value(QStringLiteral("state_ui")).toObject();
        QVERIFY2(ui.value(QStringLiteral("detail.denoise.enabled")).toBool() == tc.expEnabled, tc.name);
        QVERIFY2(near(ui.value(QStringLiteral("detail.denoise.luma")).toDouble(), tc.expLuma), tc.name);
        QVERIFY2(near(ui.value(QStringLiteral("detail.denoise.chroma")).toDouble(), tc.expChroma), tc.name);
        QVERIFY2(near(ui.value(QStringLiteral("detail.denoise.coarse")).toDouble(), tc.expCoarse), tc.name);
        QVERIFY2(ui.contains(QStringLiteral("detail.denoise.raw_level")), tc.name);
        QVERIFY2(ui.contains(QStringLiteral("detail.denoise.chroma_mode")), tc.name);
    }
}

void AgentDenoiseTests::testLegacyDenoiseUntouchedAndAllowedInputs() {
    rawlab::CatalogRepository catalog;
    // Linux 细节面板并排显示旧降噪与小波降噪，助手只改小波、不清零旧两项。
    rawlab::DarkroomState state;
    state.params.rawNoiseReduction = 2;
    state.params.chromaDenoise = 1;
    const auto res = rawlab::AgentParameterMapper::applyChanges(
        parseObj(R"({"detail.denoise.luma":24.0})"), state, catalog,
        QStringLiteral("absolute"), QStringLiteral("ui"), true, false, std::nullopt,
        QStringLiteral("win-dn"), nullptr, true, false
    );
    QVERIFY(state.params.waveletDenoise.enabled);
    QVERIFY(near(state.params.waveletDenoise.luma, 24.0));
    QCOMPARE(state.params.rawNoiseReduction, 2);
    QCOMPARE(state.params.chromaDenoise, 1);
    QVERIFY(res.clampedFields.isEmpty());

    // 普通图片、X3F、旧处理版本允许调小波降噪。
    struct InputCase { const char* name; bool isRaster; bool isX3f; uint32_t pv; };
    for (const auto& ic : std::vector<InputCase>{
             {"raster", true, false, 5u},
             {"x3f", false, true, 5u},
             {"legacy_v1", false, false, 1u},
         }) {
        rawlab::DarkroomState s;
        s.params.rasterInput = ic.isRaster;
        s.params.x3fInput = ic.isX3f;
        s.params.processingVersion = ic.pv;
        const auto r = rawlab::AgentParameterMapper::applyChanges(
            parseObj(R"({"detail.denoise.luma":19.0})"), s, catalog,
            QStringLiteral("absolute"), QStringLiteral("ui"), true, ic.isRaster, std::nullopt,
            QStringLiteral("win-dn"), nullptr, true, false
        );
        QVERIFY2(s.params.waveletDenoise.enabled && near(s.params.waveletDenoise.luma, 19.0) && r.clampedFields.isEmpty(), ic.name);
    }
}

void AgentDenoiseTests::testBlockedWhenAiActivePreparingOrUnsupported() {
    rawlab::CatalogRepository catalog;
    struct BlockCase { const char* name; bool aiEnabled; bool aiPreparing; bool wavAvail; };
    for (const auto& bc : std::vector<BlockCase>{
             {"ai_enabled", true, false, true},
             {"ai_preparing", false, true, true},
             {"wavelet_unavailable", false, false, false},
         }) {
        rawlab::DarkroomState s;
        s.params.waveletDenoise = rawlab::WaveletDenoiseState{true, 5.0f, 20.0f, 30.0f};
        s.params.aiDenoiseEnabled = bc.aiEnabled;
        const auto before = s.params.waveletDenoise;
        const auto res = rawlab::AgentParameterMapper::applyChanges(
            parseObj(R"({"light.exposure":0.4,"detail.denoise.luma":55.0,"detail.denoise.enabled":false})"),
            s, catalog, QStringLiteral("absolute"), QStringLiteral("ui"), true, false, std::nullopt,
            QStringLiteral("win-dn"), nullptr, bc.wavAvail, bc.aiPreparing
        );
        QVERIFY2(near(s.params.exposureEv, 0.4), bc.name);
        QVERIFY2(s.params.waveletDenoise == before, bc.name);
        QVERIFY2(res.appliedFields == QStringList{QStringLiteral("light.exposure")}, bc.name);
        QVERIFY2(res.clampedFields.contains(QStringLiteral("detail.denoise.luma")), bc.name);
        QVERIFY2(res.clampedFields.contains(QStringLiteral("detail.denoise.enabled")), bc.name);
    }
}

void AgentDenoiseTests::testEndToEndSocketStatePresetAndSingleStepUndo() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-ag-dn-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString photo = tmp.filePath(QStringLiteral("a.png"));
    const QString fixture = QDir(repoRootPath()).filePath(QStringLiteral("lutools/tests/fixtures/golden-raster.png"));
    QVERIFY(QFile::copy(fixture, photo));

    rawlab::DevelopController ctrl;
    ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
    ctrl.setPreviewLongEdge(256);
    ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl.openFile(photo);
    QObject::connect(ctrl.agent(), &rawlab::AgentController::stateChanged, &ctrl, [&ctrl] {
        if (ctrl.agent()->confirmationPending()) ctrl.agent()->allowPendingTakeover();
    });
    QVERIFY(ctrl.agent()->startIpcServer(tmp.filePath(QStringLiteral("ipc")), QStringLiteral("win-dn-e2e")));
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u, 8000);

    int reqId = 1;
    const auto call = [&](const QString& method, const QJsonObject& params = {}) {
        return callRpcPumpingEvents(ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), method, params, reqId++);
    };

    const auto beforeWavelet = ctrl.darkroomState().params.waveletDenoise;
    const QJsonObject st0 = call(QStringLiteral("get_state")).value(QStringLiteral("result")).toObject();
    const QJsonObject ui0 = st0.value(QStringLiteral("state_ui")).toObject();
    QCOMPARE(ui0.value(QStringLiteral("detail.denoise.enabled")).toBool(), beforeWavelet.enabled);
    QVERIFY(ui0.contains(QStringLiteral("detail.denoise.luma")));
    QVERIFY(ui0.contains(QStringLiteral("detail.denoise.chroma")));
    QVERIFY(ui0.contains(QStringLiteral("detail.denoise.coarse")));
    QVERIFY(ui0.contains(QStringLiteral("detail.denoise.raw_level")));
    QVERIFY(ui0.contains(QStringLiteral("detail.denoise.chroma_mode")));

    const QJsonObject reply = call(QStringLiteral("apply_edits"), QJsonObject{
        {QStringLiteral("session_id"), QStringLiteral("s-dn")},
        {QStringLiteral("mode"), QStringLiteral("absolute")},
        {QStringLiteral("units"), QStringLiteral("ui")},
        {QStringLiteral("changes"), parseObj(R"({"detail.denoise.luma":10.0,"detail.denoise.chroma":72.0,"detail.denoise.coarse":100.0})")},
        {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_mcp")},
                                                   {QStringLiteral("source_note"), QStringLiteral("clean denoise")}}},
    }).value(QStringLiteral("result")).toObject();
    QVERIFY(reply.value(QStringLiteral("applied")).toBool());
    QVERIFY(ctrl.waveletEnabled());
    QCOMPARE(ctrl.waveletPreset(), QStringLiteral("clean"));
    QVERIFY(near(ctrl.waveletLuma(), 10.0));
    QVERIFY(near(ctrl.waveletChroma(), 72.0));
    QVERIFY(near(ctrl.waveletCoarse(), 100.0));
    QCOMPARE(ctrl.undoCount(), 1);

    (void)call(QStringLiteral("release"), {{QStringLiteral("session_id"), QStringLiteral("s-dn")}});
    ctrl.undo();
    QVERIFY(ctrl.darkroomState().params.waveletDenoise == beforeWavelet);
}

QTEST_MAIN(AgentDenoiseTests)
#include "agent_denoise_tests.moc"
