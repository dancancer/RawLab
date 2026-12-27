#include "agent_rpc_client.h"

#include "Agent/AgentController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/LocalTools/LocalToolsController.h"

#include <QFile>
#include <QJsonArray>
#include <QLocale>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <functional>

// docs/design/agent-ipc-v1.md 3.3：修改落在它原本要改的那张照片上，用户后来的改动优先，没写进去的要说出来。
// 每一条都经真实的本机套接字发请求。

namespace {

constexpr const char* kOtherPhoto = "AI 助手的修改是给另一张照片的，没有应用。";
constexpr const char* kNotApplied = "AI 助手的修改没有应用。";
constexpr const char* kMasksNotSeen = "AI 助手没有看到最新的蒙版，已保留当前蒙版。";
constexpr const char* kInvalidMasks = "AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。";

QJsonArray jsonArray(const char* text) { return QJsonDocument::fromJson(text).array(); }

// 两张照片、一个窗口。默认一弹出询问就允许；whilePrompting 在允许之前同步执行，中间不经过事件循环。
struct AgentWindow {
    QTemporaryDir tmp{QStringLiteral("/tmp/rl-rules-XXXXXX")};
    QString photo = tmp.filePath(QStringLiteral("a.png"));
    QString otherPhoto = tmp.filePath(QStringLiteral("b.png"));
    rawlab::DevelopController ctrl;
    rawlab::EditStoreBridge disk;  // 另一个程序
    int prompts = 0;
    bool answerPrompt = true;
    std::function<void()> whilePrompting;
    bool ready = false;

    AgentWindow() {
        const QString fixture = QDir(repoRootPath()).filePath(QStringLiteral("lutools/tests/fixtures/golden-raster.png"));
        if (!QFile::copy(fixture, photo) || !QFile::copy(fixture, otherPhoto)) return;
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(256);
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        disk.setDataDir(ctrl.dataDir());
        ctrl.openFile(photo);
        QObject::connect(ctrl.agent(), &rawlab::AgentController::stateChanged, &ctrl, [this] {
            if (!ctrl.agent()->confirmationPending()) {
                asking_ = false;
                return;
            }
            if (asking_) return;
            asking_ = true;
            ++prompts;
            if (whilePrompting) std::exchange(whilePrompting, nullptr)();
            if (answerPrompt) ctrl.agent()->allowPendingTakeover();
        });
        ready = ctrl.agent()->startIpcServer(tmp.filePath(QStringLiteral("ipc")), QStringLiteral("win-rules")) &&
                QTest::qWaitFor([this] { return ctrl.settledEpoch() > 0u; }, 8000);
    }

    QJsonObject call(const QString& method, const QJsonObject& params = {}) {
        return callRpcPumpingEvents(ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), method, params, ++requestId_);
    }
    QJsonObject read() { return call(QStringLiteral("get_state")).value(QStringLiteral("result")).toObject(); }
    QJsonObject release(const QString& session = QStringLiteral("s")) {
        return call(QStringLiteral("release"), {{QStringLiteral("session_id"), session}});
    }

    static QJsonObject editParams(const QJsonObject& changes, const QJsonObject& more = {}) {
        QJsonObject params{
            {QStringLiteral("session_id"), QStringLiteral("s")},
            {QStringLiteral("changes"), changes},
            {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_mcp")},
                                                       {QStringLiteral("source_note"), QStringLiteral("note")}}},
        };
        for (auto it = more.constBegin(); it != more.constEnd(); ++it) params.insert(it.key(), it.value());
        return params;
    }
    QJsonObject edit(const QJsonObject& changes, const QJsonObject& more = {}) {
        return call(QStringLiteral("apply_edits"), editParams(changes, more));
    }
    // 改一处蒙版，旁边带一个滑块：蒙版部分不写入时滑块仍要生效。
    QJsonObject editMasks(const QJsonValue& masks, double contrast) {
        return edit({{QStringLiteral("local.masks"), masks}, {QStringLiteral("light.contrast"), contrast}},
                    {{QStringLiteral("mode"), QStringLiteral("absolute")}});
    }

    const rawlab::LocalMaskStackState& masks() const { return ctrl.darkroomState().params.localMasks; }
    // 从磁盘换上一叠蒙版，其余调整归零。
    bool putMasks(const QJsonObject& stack) {
        rawlab::DarkroomState state;
        state.params.rasterInput = true;
        state.params.localMasks = rawlab::LocalMaskStackState::fromJson(stack).normalized();
        if (!ctrl.flushPendingSave() || !disk.savePhotoEdit(photo, state, true)) return false;
        ctrl.checkExternalStoreNow();
        return masks() == state.params.localMasks;
    }
    double savedExposure() {
        rawlab::CatalogRepository catalog;
        rawlab::DarkroomState state;
        return disk.loadPhotoEdit(photo, catalog, state, nullptr, true) ? static_cast<double>(state.params.exposureEv) : 0.0;
    }
    QVariantMap lastStep() const {
        const QVariantList steps = ctrl.agent()->stepsModel();
        return steps.isEmpty() ? QVariantMap() : steps.last().toMap();
    }

private:
    int requestId_ = 0;
    bool asking_ = false;
};

QString reasonOf(const QJsonObject& reply) {
    if (reply.contains(QStringLiteral("error"))) {
        return reply.value(QStringLiteral("error"))[QStringLiteral("data")][QStringLiteral("reason")].toString();
    }
    return reply.value(QStringLiteral("result"))[QStringLiteral("mask_edit")][QStringLiteral("reason")].toString();
}

bool leftOut(const QJsonObject& reply) {
    return reply.value(QStringLiteral("result"))[QStringLiteral("clamped_fields")].toArray().contains(QStringLiteral("local.masks"));
}

QByteArray text(const QJsonObject& json) { return QJsonDocument(json).toJson().left(700); }

bool near(double a, double b) { return std::abs(a - b) < 1e-4; }

const QJsonObject kFaceAndSky = QJsonDocument::fromJson(R"({"layers":[
    {"id":"face","name":"Face","components":[{"id":"f1","kind":"brush","brush":{"strokes":[{"radius":0.05,"points":[{"x":0.3,"y":0.4},{"x":0.4,"y":0.5}]}]}}],
     "adjustments":{"exposure_ev":0.5}},
    {"id":"sky","name":"Sky","components":[{"id":"s1","kind":"linear_gradient"}],"adjustments":{"contrast":0.2}}]})").object();

const QJsonArray kEditFace = jsonArray(R"([{"id":"face","adjustments":{"shadows":-0.3}}])");
const QJsonArray kEditSky = jsonArray(R"([{"id":"sky","adjustments":{"shadows":-0.3}}])");

}  // namespace

class AgentEditRulesTests : public QObject {
    Q_OBJECT

private slots:
    void anEditForAnotherPhotoIsRefusedBeforeAnyPrompt();
    void anEditWithoutATargetIsForThePhotoLastRead();
    void switchingThePhotoWhileThePromptWaitsEndsTheRequest();
    void theSharedMaskCasesGiveTheSameAnswerThroughTheSocket();
    void aLayerTheUserHasChangedStaysAsTheUserLeftIt();
    void whatTheAgentWroteCountsAsReadUnlessTheUserChangedSomething();
    void whatAnotherProgramHasSavedIsNotLost();
    void everyOutcomeIsSaidInTheLanguageOfTheApp();
    void aRequestThatNeverStartsIsNotDroppedSilently();
    void theRefusalStaysInTheStatusLine();
    void aSessionUsedAgainGetsItsOwnBaseline();
    void aRunningStrokeIsKeptAsItsOwnStep();
    void quarterTurnsGoRound();
};

void AgentEditRulesTests::anEditForAnotherPhotoIsRefusedBeforeAnyPrompt() {
    AgentWindow w;
    QVERIFY(w.ready);
    QCOMPARE(w.read().value(QStringLiteral("photo_path")).toString(), w.photo);

    const QJsonObject changes{{QStringLiteral("light.exposure"), 0.5}};
    const QJsonObject forOther{{QStringLiteral("target_photo_path"), w.otherPhoto}};
    const QJsonObject refused = w.edit(changes, forOther);
    QCOMPARE(reasonOf(refused), QStringLiteral("photo_mismatch"));
    QCOMPARE(refused.value(QStringLiteral("error"))[QStringLiteral("code")].toInt(), -32602);
    QCOMPARE(w.prompts, 0);
    QVERIFY(!w.ctrl.agent()->takeoverLocked());
    QVERIFY(near(w.ctrl.exposureEv(), 0.0));
    QCOMPARE(w.ctrl.undoCount(), 0);
    QCOMPARE(w.ctrl.saveStatusText(), w.ctrl.trKey(QString::fromUtf8(kOtherPhoto)));
    QVERIFY(w.ctrl.agent()->stepsModel().isEmpty());

    QCOMPARE(reasonOf(w.call(QStringLiteral("render_preview"), forOther)), QStringLiteral("photo_mismatch"));
    QCOMPARE(reasonOf(w.call(QStringLiteral("get_scopes"), forOther)), QStringLiteral("photo_mismatch"));

    // 同一张照片换个写法（链接）仍是同一张。
    const QString link = w.tmp.filePath(QStringLiteral("link.png"));
    QVERIFY(QFile::link(w.photo, link));
    const QJsonObject applied = w.edit(changes, {{QStringLiteral("target_photo_path"), link}});
    QVERIFY2(applied.contains(QStringLiteral("result")), text(applied));
    QVERIFY(near(w.ctrl.exposureEv(), 0.5));
    QVERIFY(w.release().contains(QStringLiteral("result")));
    w.ctrl.openFile(w.otherPhoto);
    QVERIFY(near(w.ctrl.exposureEv(), 0.0));
}

void AgentEditRulesTests::anEditWithoutATargetIsForThePhotoLastRead() {
    AgentWindow w;
    QVERIFY(w.ready);
    const QJsonObject changes{{QStringLiteral("light.exposure"), 0.5}};
    (void)w.read();
    w.ctrl.openFile(w.otherPhoto);
    QCOMPARE(reasonOf(w.edit(changes)), QStringLiteral("photo_mismatch"));
    QCOMPARE(w.prompts, 0);
    QVERIFY(near(w.ctrl.exposureEv(), 0.0));

    // 接管结束后也一样：迟到的修改不能落到后来打开的照片上。
    w.ctrl.openFile(w.photo);
    QVERIFY(w.edit(changes).contains(QStringLiteral("result")));
    (void)w.release();
    w.ctrl.openFile(w.otherPhoto);
    QCOMPARE(reasonOf(w.edit(changes)), QStringLiteral("photo_mismatch"));
    QVERIFY(near(w.ctrl.exposureEv(), 0.0));

    QCOMPARE(w.read().value(QStringLiteral("photo_path")).toString(), w.otherPhoto);
    QVERIFY(w.edit(changes).contains(QStringLiteral("result")));
    QVERIFY(near(w.ctrl.exposureEv(), 0.5));

    // 从没读过的助手点名改过一张，之后不点名的修改也算给那张。
    AgentWindow unread;
    QVERIFY(unread.ready);
    QVERIFY(unread.edit(changes, {{QStringLiteral("target_photo_path"), unread.photo}}).contains(QStringLiteral("result")));
    (void)unread.release();
    unread.ctrl.openFile(unread.otherPhoto);
    QCOMPARE(reasonOf(unread.edit(changes)), QStringLiteral("photo_mismatch"));
    QVERIFY(near(unread.ctrl.exposureEv(), 0.0));
}

void AgentEditRulesTests::switchingThePhotoWhileThePromptWaitsEndsTheRequest() {
    for (const bool closes : {false, true}) {
        AgentWindow w;
        QVERIFY(w.ready);
        (void)w.read();
        w.answerPrompt = false;
        w.whilePrompting = [&] { closes ? w.ctrl.clearPhoto() : w.ctrl.openFile(w.otherPhoto); };
        const QJsonObject changes{{QStringLiteral("light.exposure"), 0.5}};
        const QJsonObject refused = w.edit(changes);
        QCOMPARE(reasonOf(refused), QStringLiteral("photo_changed"));
        QCOMPARE(refused.value(QStringLiteral("error"))[QStringLiteral("code")].toInt(), -32602);
        QVERIFY(!w.ctrl.agent()->confirmationPending());
        QVERIFY(!w.ctrl.agent()->takeoverLocked());
        QVERIFY(near(w.ctrl.exposureEv(), 0.0));
        QCOMPARE(w.ctrl.undoCount(), 0);
        const QString said = w.ctrl.trKey(QString::fromUtf8(kOtherPhoto));
        QCOMPARE(w.ctrl.saveStatusText(), said);
        QCOMPARE(w.lastStep().value(QStringLiteral("detail")).toString(), said);
        QCOMPARE(w.lastStep().value(QStringLiteral("status")).toString(), QStringLiteral("failed"));

        // 用户没有拒绝，同一个会话可以再问一次。
        w.ctrl.openFile(w.otherPhoto);
        w.answerPrompt = true;
        (void)w.read();
        QVERIFY(w.edit(changes).contains(QStringLiteral("result")));
        QCOMPARE(w.prompts, 2);
        QVERIFY(near(w.ctrl.exposureEv(), 0.5));
    }
}

void AgentEditRulesTests::theSharedMaskCasesGiveTheSameAnswerThroughTheSocket() {
    QFile file(QDir(repoRootPath()).filePath(QStringLiteral("Shared/fixtures/agent-mask-edits-v1.json")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject fixture = QJsonDocument::fromJson(file.readAll()).object();
    const QJsonObject presets = fixture.value(QStringLiteral("stored_presets")).toObject();
    AgentWindow w;
    QVERIFY(w.ready);
    int withRecord = 0;
    int plain = 0;
    for (const QJsonValue& value : fixture.value(QStringLiteral("cases")).toArray()) {
        const QJsonObject c = value.toObject();
        const bool known = c.value(QStringLiteral("client_known")).toBool();
        if (!known && !c.value(QStringLiteral("client_smoke")).toBool()) continue;
        ++(known ? withRecord : plain);
        const QByteArray id = c.value(QStringLiteral("id")).toString().toUtf8();
        const QJsonObject stored = presets.value(c.value(QStringLiteral("stored")).toString()).toObject();
        const QJsonValue read = known ? c.value(QStringLiteral("known")) : c.value(QStringLiteral("stored"));
        if (!read.isNull()) {
            QVERIFY2(w.putMasks(presets.value(read.toString()).toObject()), id);
            QVERIFY2(!w.read().isEmpty(), id);
        }
        QVERIFY2(w.putMasks(stored), id);
        const rawlab::LocalMaskStackState before = w.masks();

        const QJsonObject reply = w.editMasks(c.value(QStringLiteral("edit")), 4.0);
        const QString expected = c.value(QStringLiteral("expected_reason")).toString();
        QVERIFY2(reasonOf(reply) == expected, id + ": " + text(reply));
        QVERIFY2(near(w.ctrl.contrast(), 0.04), id);
        QVERIFY2(leftOut(reply) == (expected != QStringLiteral("ok")), id);
        if (c.contains(QStringLiteral("expected_masks"))) {
            const auto wanted = rawlab::LocalMaskStackState::fromJson(c.value(QStringLiteral("expected_masks")).toObject()).normalized();
            QVERIFY2(w.masks().toJson() == wanted.toJson(), id);
        } else {
            QVERIFY2(w.masks() == before, id);
        }
        QVERIFY2(w.release().contains(QStringLiteral("result")), id);
    }
    QCOMPARE(withRecord, 12);
    QVERIFY(plain >= 15);
}

void AgentEditRulesTests::aLayerTheUserHasChangedStaysAsTheUserLeftIt() {
    AgentWindow w;
    QVERIFY(w.ready);
    QVERIFY(w.putMasks(kFaceAndSky));
    (void)w.read();
    auto* tools = w.ctrl.localTools();
    tools->setLocalAdjustment(0, QStringLiteral("exposureEv"), 0.8);
    QCOMPARE(tools->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::RadialGradient)), 2);
    const rawlab::LocalMaskStackState byUser = w.masks();

    for (const double contrast : {10.0, 20.0}) {  // 被拒绝不算读过，原样再发还是不行
        const QJsonObject refused = w.editMasks(kEditFace, contrast);
        QVERIFY2(reasonOf(refused) == QStringLiteral("changed_since_read"), text(refused));
        QVERIFY(leftOut(refused));
        QVERIFY(w.masks() == byUser);
        QVERIFY(near(w.ctrl.contrast(), contrast / 100.0));
    }

    (void)w.read();
    const rawlab::DarkroomState before = w.ctrl.darkroomState();
    const QJsonObject applied = w.editMasks(kEditFace, 30.0);
    QVERIFY2(reasonOf(applied) == QStringLiteral("ok"), text(applied));
    QVERIFY(!leftOut(applied));
    QVERIFY(near(static_cast<double>(w.masks().layers.at(0).adjustments.shadows), -0.3));
    QVERIFY(near(static_cast<double>(w.masks().layers.at(0).adjustments.exposureEv), 0.8));
    QCOMPARE(w.masks().layers.size(), size_t{3});

    (void)w.release();
    w.ctrl.undo();
    QVERIFY(w.ctrl.darkroomState().params == before.params);
    QCOMPARE(w.masks().toJson(), before.params.localMasks.toJson());
}

void AgentEditRulesTests::whatTheAgentWroteCountsAsReadUnlessTheUserChangedSomething() {
    AgentWindow w;
    QVERIFY(w.ready);
    QVERIFY(w.putMasks(kFaceAndSky));
    (void)w.read();
    QCOMPARE(reasonOf(w.editMasks(kEditFace, 5.0)), QStringLiteral("ok"));
    QCOMPARE(reasonOf(w.editMasks(jsonArray(R"([{"id":"face","amount":60}])"), 6.0)), QStringLiteral("ok"));
    QCOMPARE(w.masks().layers.at(0).amount, 60.0f);
    QVERIFY(near(static_cast<double>(w.masks().layers.at(0).adjustments.shadows), -0.3));

    // 用户改了 sky，助手只改 face：照常写入，但 sky 仍算没读过，不能被这次写入带成“读过”。
    w.ctrl.localTools()->setLocalAdjustment(1, QStringLiteral("contrast"), 0.6);
    QCOMPARE(reasonOf(w.editMasks(jsonArray(R"([{"id":"glow","kind":"radial"}])"), 7.0)), QStringLiteral("ok"));
    // 用户的改动夹在中间，助手自己写过的和刚加的图层也不用重读。
    QCOMPARE(reasonOf(w.editMasks(jsonArray(R"([{"id":"face","amount":50},{"id":"glow","amount":40}])"), 7.5)), QStringLiteral("ok"));
    QCOMPARE(w.masks().layers.at(0).amount, 50.0f);
    QCOMPARE(w.masks().layers.at(2).amount, 40.0f);
    const rawlab::LocalMaskStackState byUser = w.masks();
    QCOMPARE(reasonOf(w.editMasks(kEditSky, 8.0)), QStringLiteral("changed_since_read"));
    QVERIFY(w.masks() == byUser);

    // 用户删掉的图层，助手改过别的图层之后也不能加回来。
    w.ctrl.localTools()->removeLayer(1);
    QCOMPARE(w.masks().layers.size(), size_t{2});
    QCOMPARE(reasonOf(w.editMasks(kEditFace, 8.5)), QStringLiteral("ok"));
    QCOMPARE(reasonOf(w.editMasks(jsonArray(R"([{"id":"sky","kind":"radial"}])"), 8.6)), QStringLiteral("changed_since_read"));
    QCOMPARE(w.masks().layers.size(), size_t{2});
    QVERIFY(w.putMasks(kFaceAndSky));

    // 接管结束就忘掉看过的蒙版。
    (void)w.read();
    (void)w.release();
    QCOMPARE(reasonOf(w.editMasks(kEditSky, 9.0)), QStringLiteral("changed_since_read"));
    (void)w.read();
    QCOMPARE(reasonOf(w.editMasks(kEditSky, 9.0)), QStringLiteral("ok"));
}

void AgentEditRulesTests::whatAnotherProgramHasSavedIsNotLost() {
    const auto saveElsewhere = [](AgentWindow& w) {
        rawlab::DarkroomState theirs = w.ctrl.darkroomState();
        theirs.params.exposureEv = -0.5f;
        theirs.params.localMasks.layers.at(0).amount = 30.0f;
        QVERIFY(w.disk.savePhotoEdit(w.photo, theirs, true));
    };
    {
        AgentWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.putMasks(kFaceAndSky));
        (void)w.read();
        w.whilePrompting = [&] { saveElsewhere(w); };
        const QJsonObject reply = w.editMasks(kEditFace, 10.0);
        QCOMPARE(reasonOf(reply), QStringLiteral("changed_since_read"));
        QVERIFY(near(w.ctrl.exposureEv(), -0.5));
        QVERIFY(near(w.ctrl.contrast(), 0.1));
        QCOMPARE(w.masks().layers.at(0).amount, 30.0f);
        QVERIFY(near(w.savedExposure(), -0.5));
    }
    {
        // 窗口里还有没保存的改动：两边都不能覆盖，这次修改以后再来。
        AgentWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.putMasks(kFaceAndSky));
        (void)w.read();
        w.ctrl.setAutoSaveTimerEnabled(false);
        w.whilePrompting = [&] {
            w.ctrl.setSaturation(0.4, false);
            saveElsewhere(w);
        };
        const QJsonObject changes{{QStringLiteral("light.contrast"), 10.0}};
        QCOMPARE(reasonOf(w.edit(changes)), QStringLiteral("busy"));
        QVERIFY(near(w.savedExposure(), -0.5));
        QVERIFY(near(w.ctrl.exposureEv(), 0.0));
        QVERIFY(near(w.ctrl.saturation(), 0.4));
        QVERIFY(near(w.ctrl.contrast(), 0.0));
        QVERIFY(w.ctrl.externalReloadBannerVisible());
        QVERIFY(!w.ctrl.agent()->takeoverLocked());
        QCOMPARE(w.ctrl.saveStatusText(), w.ctrl.trKey(QString::fromUtf8(kNotApplied)));

        w.ctrl.acceptExternalReload();
        QVERIFY(near(w.ctrl.exposureEv(), -0.5));
        QVERIFY(w.edit(changes).contains(QStringLiteral("result")));
        QCOMPARE(w.prompts, 1);  // 用户同意过这个会话，不再问
        QVERIFY(near(w.ctrl.contrast(), 0.1));
        QVERIFY(near(w.savedExposure(), -0.5));
    }
    {
        // 自己的保存刚写完、还没登记：不能当成别的程序改的，撤销历史也要留着。
        AgentWindow w;
        QVERIFY(w.ready);
        w.whilePrompting = [&] {
            w.ctrl.setExposureEv(0.25, false);
            QVERIFY(w.ctrl.drainPendingSaves(5000));
        };
        const QJsonObject reply = w.edit({{QStringLiteral("light.contrast"), 10.0}});
        QVERIFY2(reply.contains(QStringLiteral("result")), text(reply));
        QVERIFY(!w.ctrl.externalReloadBannerVisible());
        QCOMPARE(w.ctrl.undoCount(), 2);
        QVERIFY(near(w.savedExposure(), 0.25));
    }
    {
        // 自己的保存还没登记，别的程序紧跟着又写了一次。
        AgentWindow w;
        QVERIFY(w.ready);
        QVERIFY(w.putMasks(kFaceAndSky));
        w.whilePrompting = [&] {
            w.ctrl.setSaturation(0.4, false);
            QVERIFY(w.ctrl.drainPendingSaves(5000));
            saveElsewhere(w);
        };
        const QJsonObject reply = w.edit({{QStringLiteral("light.contrast"), 10.0}});
        QVERIFY2(reply.contains(QStringLiteral("result")), text(reply));
        QVERIFY(near(w.ctrl.exposureEv(), -0.5));
        QVERIFY(near(w.savedExposure(), -0.5));
        QCOMPARE(w.masks().layers.at(0).amount, 30.0f);
        QVERIFY(near(w.ctrl.contrast(), 0.1));
    }
}

void AgentEditRulesTests::everyOutcomeIsSaidInTheLanguageOfTheApp() {
    AgentWindow w;
    QVERIFY(w.ready);
    const QLocale before;
    const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(before); });
    struct Outcome {
        const char* name;
        QJsonObject changes;
        QByteArray untitled;  // 助手没写说明时的标题
        QByteArray fields;    // 真正改了的字段
        const char* reason;   // 说给用户的原因
        const char* status;
    };
    const QJsonArray unknownKind = jsonArray(R"([{"kind":"subject"}])");
    for (const QLocale::Language language : {QLocale::Chinese, QLocale::English, QLocale::German}) {
        QLocale::setDefault(QLocale(language));
        QVERIFY(w.putMasks(kFaceAndSky));
        const Outcome outcomes[] = {
            {"changed", {{QStringLiteral("light.contrast"), 5.0}}, "已应用", "light.contrast", "", "completed"},
            {"changed, masks left out", {{QStringLiteral("light.contrast"), 5.0}, {QStringLiteral("local.masks"), unknownKind}},
             "已应用", "light.contrast", kInvalidMasks, "completed"},
            {"only masks, left out", {{QStringLiteral("local.masks"), kEditFace}}, "未变化", "", kMasksNotSeen, "failed"},
            {"nothing changed", {{QStringLiteral("local.masks"), QJsonArray{}}}, "未变化", "", "未变化", "completed"},
            {"jump", {{QStringLiteral("light.exposure"), 3.0}}, kNotApplied, "", kNotApplied, "failed"},
            {"unsupported", {{QStringLiteral("hdr.headroom"), 1.0}}, kNotApplied, "", kNotApplied, "failed"},
        };
        for (const Outcome& o : outcomes) {
            for (const char* note : {"note", ""}) {
                const QByteArray where = QByteArray(o.name) + ", note \"" + note + "\", " + QLocale::languageToString(language).toUtf8();
                const QJsonObject provenance{{QStringLiteral("source_kind"), QStringLiteral("agent_cli")},
                                             {QStringLiteral("source_note"), QString::fromLatin1(note)}};
                const QJsonObject reply = w.edit(o.changes, {{QStringLiteral("provenance"), provenance}});
                const QString reason = w.ctrl.trKey(QString::fromUtf8(o.reason));
                const QString untitled = w.ctrl.trKey(QString::fromUtf8(o.untitled));
                const QString fields = QString::fromUtf8(o.fields);
                QVERIFY2(language == QLocale::Chinese || (!hasCjkChars(reason) && !hasCjkChars(untitled)), where);

                const QVariantMap step = w.lastStep();
                const QString title = *note ? QString::fromLatin1(note) : untitled;
                QVERIFY2(step.value(QStringLiteral("title")).toString() == title, where);
                const QString detail = fields.isEmpty() ? reason : (reason.isEmpty() ? fields : fields + QStringLiteral(" · ") + reason);
                QVERIFY2(step.value(QStringLiteral("detail")).toString() == detail, where + ": " + step.value(QStringLiteral("detail")).toByteArray());
                QVERIFY2(step.value(QStringLiteral("status")).toString() == QString::fromLatin1(o.status), where);
                const bool plain = reason.isEmpty() || qstrcmp(o.name, "nothing changed") == 0;
                QVERIFY2(w.ctrl.agent()->lastStepSummary() == (plain ? title : reason), where);
                QVERIFY2(w.ctrl.saveStatusText() == (reason.isEmpty() ? w.ctrl.trKey(QStringLiteral("已保存")) : reason),
                         where + ": " + w.ctrl.saveStatusText().toUtf8());

                if (!reply.contains(QStringLiteral("result"))) continue;
                const QJsonObject result = reply.value(QStringLiteral("result")).toObject();
                QVERIFY2(result.value(QStringLiteral("applied")).toBool(), where);
                QVERIFY2(result.value(QStringLiteral("applied_fields")).toArray().isEmpty() == fields.isEmpty(), where);
                QVERIFY2(leftOut(reply) == (o.reason == kInvalidMasks || o.reason == kMasksNotSeen), where);
            }
        }
        (void)w.release();
        QCOMPARE(w.ctrl.agent()->recentSummary(), w.ctrl.trKey(QString::fromUtf8(kNotApplied)));
    }
}

// 编辑器正忙、没人回答、等待时重新打开同一张照片：修改没有应用，都要说；用户自己拒绝的不用再说。
void AgentEditRulesTests::aRequestThatNeverStartsIsNotDroppedSilently() {
    AgentWindow w;
    QVERIFY(w.ready);
    const QString notApplied = w.ctrl.trKey(QString::fromUtf8(kNotApplied));
    const auto refused = [&](const char* session, const char* reason, const QString& line, int newSteps) {
        w.ctrl.setExposureEv(w.ctrl.exposureEv() + 0.1, false);  // 状态栏换回“已保存”
        QVERIFY(w.ctrl.flushPendingSave());
        const qsizetype steps = w.ctrl.agent()->stepsModel().size();
        const QString before = w.ctrl.saveStatusText();
        QVERIFY(before != notApplied);
        const QJsonObject reply = w.edit({{QStringLiteral("light.contrast"), 10.0}}, {{QStringLiteral("session_id"), QString::fromLatin1(session)}});
        QVERIFY2(reasonOf(reply) == QString::fromLatin1(reason), text(reply));
        QVERIFY2(w.ctrl.saveStatusText() == (line.isEmpty() ? before : line), session);
        QCOMPARE(w.ctrl.agent()->stepsModel().size(), steps + newSteps);
        if (newSteps > 0) QCOMPARE(w.lastStep().value(QStringLiteral("detail")).toString(), line);
        QVERIFY(!w.ctrl.agent()->takeoverLocked());
        QVERIFY(near(w.ctrl.contrast(), 0.0));
    };
    w.ctrl.setCropToolActive(true);
    refused("busy", "busy", notApplied, 0);
    w.ctrl.setCropToolActive(false);
    QCOMPARE(w.prompts, 0);

    w.whilePrompting = [&] { w.ctrl.openFile(w.photo); };
    refused("reopened", "busy", notApplied, 1);
    w.answerPrompt = false;
    w.whilePrompting = [&] { w.ctrl.agent()->denyPendingTakeover(); };
    refused("denied", "user_revoked", {}, 0);
    w.ctrl.agent()->setConfirmTimeoutMsForTest(120);
    refused("nobody", "user_revoked", notApplied, 1);
}

// 状态栏先显示导出提示，再显示保存状态。上次导出的提示不能挡住原因；
// 用户刚动过滑块、自动保存还排着队时，“已保存”也不能马上把它盖掉。
void AgentEditRulesTests::theRefusalStaysInTheStatusLine() {
    AgentWindow w;
    QVERIFY(w.ready);
    QVERIFY(w.putMasks(kFaceAndSky));
    const QString target = w.tmp.filePath(QStringLiteral("out.jpg"));
    w.ctrl.startExport(target, 0, 0, 90, 0, 0, 0, false, false);
    QTRY_VERIFY_WITH_TIMEOUT(!w.ctrl.exporting() && !w.ctrl.exportStatusMessage().isEmpty(), 15000);

    const QJsonObject changes{{QStringLiteral("local.masks"), kEditFace}};
    const QString said = w.ctrl.trKey(QString::fromUtf8(kMasksNotSeen));
    QCOMPARE(reasonOf(w.edit(changes)), QStringLiteral("changed_since_read"));
    QCOMPARE(w.ctrl.saveStatusText(), said);
    QVERIFY(w.ctrl.exportStatusMessage().isEmpty());

    w.ctrl.agent()->stopActiveTakeover();
    w.whilePrompting = [&] { w.ctrl.setExposureEv(0.25, false); };
    QCOMPARE(reasonOf(w.edit(changes, {{QStringLiteral("session_id"), QStringLiteral("next")}})), QStringLiteral("changed_since_read"));
    QTest::qWait(900);  // 自动保存 250 毫秒，磁盘检查 450 毫秒
    QCOMPARE(w.ctrl.saveStatusText(), said);
    QVERIFY(near(w.savedExposure(), 0.25));
    QCOMPARE(w.ctrl.undoCount(), 1);
}

void AgentEditRulesTests::aSessionUsedAgainGetsItsOwnBaseline() {
    AgentWindow w;
    QVERIFY(w.ready);
    const auto baselineOf = [](const QJsonObject& reply) {
        return reply.value(QStringLiteral("result"))[QStringLiteral("baseline_snapshot_id")].toString();
    };
    const QString first = baselineOf(w.edit({{QStringLiteral("light.contrast"), 10.0}}));
    QVERIFY(!first.isEmpty());
    (void)w.release();
    QCOMPARE(w.ctrl.agent()->recentBaselineSnapshotId(), first);

    QCOMPARE(w.ctrl.localTools()->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::RadialGradient)), 0);
    w.ctrl.setExposureEv(0.7, false);
    const rawlab::DarkroomState byUser = w.ctrl.darkroomState();
    const QString second = baselineOf(w.edit({{QStringLiteral("light.contrast"), 10.0}}));
    QVERIFY(!second.isEmpty() && second != first);
    (void)w.release();
    QCOMPARE(w.ctrl.agent()->recentBaselineSnapshotId(), second);

    // 另一张照片上不能恢复，回来以后也只回到第二次接管之前。
    QVERIFY(w.ctrl.agent()->restoreBeforeAgentEdit());
    QVERIFY(near(w.ctrl.exposureEv(), 0.7));
    QVERIFY(near(w.ctrl.contrast(), 0.1));
    QCOMPARE(w.masks().toJson(), byUser.params.localMasks.toJson());

    (void)w.edit({{QStringLiteral("light.contrast"), 10.0}});
    (void)w.release();
    w.ctrl.openFile(w.otherPhoto);
    QVERIFY(!w.ctrl.agent()->restoreBeforeAgentEdit());
    QCOMPARE(w.ctrl.undoCount(), 0);
}

void AgentEditRulesTests::aRunningStrokeIsKeptAsItsOwnStep() {
    AgentWindow w;
    QVERIFY(w.ready);
    QVERIFY(w.putMasks(kFaceAndSky));
    auto* tools = w.ctrl.localTools();
    // 第一轮要问用户；第二轮同一个会话已经同意过，修改直接到。
    for (const int round : {1, 2}) {
        (void)w.read();
        const int undoBefore = w.ctrl.undoCount();
        tools->setActiveTool(rawlab::LocalToolsController::ToolLocalMasks);
        tools->setSelectedLayerIndex(0);
        tools->setSelectedComponentIndex(0);
        const size_t strokes = w.masks().layers.at(0).components.at(0).brush.strokes.size();
        tools->beginBrushStroke(0.6, 0.6);
        tools->appendBrushPoint(0.7, 0.7);
        const QJsonObject reply = w.editMasks(QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("sky")},
                                                                     {QStringLiteral("amount"), 90 - 10 * round}}}, 10.0 * round);
        QVERIFY2(reasonOf(reply) == QStringLiteral("ok"), text(reply));
        QCOMPARE(w.prompts, 1);
        QCOMPARE(w.masks().layers.at(0).components.at(0).brush.strokes.size(), strokes + 1u);
        QCOMPARE(w.masks().layers.at(1).amount, 90.0f - 10.0f * static_cast<float>(round));
        QCOMPARE(w.ctrl.undoCount(), undoBefore + 2);
        QVERIFY(w.ctrl.agent()->takeoverLocked());
        tools->setActiveTool(rawlab::LocalToolsController::ToolLocalMasks);
        QCOMPARE(tools->activeTool(), 0);
        (void)w.release();
        w.ctrl.undo();
        QCOMPARE(w.masks().layers.at(0).components.at(0).brush.strokes.size(), strokes + 1u);
        w.ctrl.redo();
    }
}

void AgentEditRulesTests::quarterTurnsGoRound() {
    AgentWindow w;
    QVERIFY(w.ready);
    const auto turn = [&](double by, const char* mode) {
        return w.edit({{QStringLiteral("geometry.quarter_turns"), by}}, {{QStringLiteral("mode"), QString::fromLatin1(mode)}});
    };
    const struct { double by; const char* mode; int result; } steps[] = {
        {-1.0, "diff", 3}, {1.0, "diff", 0}, {3.0, "absolute", 3}, {1.0, "diff", 0}, {5.0, "absolute", 1}, {-1.0, "absolute", 3},
    };
    for (const auto& step : steps) {
        const QJsonObject reply = turn(step.by, step.mode);
        QCOMPARE(w.ctrl.darkroomState().params.geometry.quarterTurns, step.result);
        QVERIFY2(reply.value(QStringLiteral("result"))[QStringLiteral("clamped_fields")].toArray().isEmpty(), text(reply));
    }
}

QTEST_MAIN(AgentEditRulesTests)
#include "agent_edit_rules_tests.moc"
