#include "agent/agent_rpc_client.h"

#include "Agent/AgentController.h"
#include "Agent/AgentIpcServer.h"
#include "Agent/AgentScopesHelper.h"
#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/LocalTools/LocalToolsController.h"
#include "Bridge/SubjectMask/SubjectMaskController.h"
#include "Bridge/Workflow/WorkflowController.h"
#include "sony2fuji_c.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUrl>

#include <atomic>
#include <cmath>
#include <cstring>
#include <future>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace {

QString sony2fujiCliPath() {
    const QDir buildDir(QString::fromUtf8(RAWLAB_LUTOOLS_BUILD_DIR));
    const QString inBin = buildDir.filePath(QStringLiteral("bin/sony2fuji"));
    if (QFileInfo::exists(inBin)) return inBin;
    return buildDir.filePath(QStringLiteral("sony2fuji"));
}

}  // namespace

class AgentTakeoverTests : public QObject {
    Q_OBJECT

private slots:
    void testUdsDiscoveryPermissionsStaleSweeperAndAuth();
    void testFirstTakeoverConfirmationDenyTimeoutAllowAndStop();
    void testGuardrailsSnapshotsProvenanceAndAtomicUndo();
    void testRestoringTheBaselineKeepsAiOffForNormalX3f();
    void testZeroWritePreviewAndSingleSourceScopesFixtures();
    void testLiveSony2fujiCliTakeoverQmlLockingAndSixLocaleL10n();
    void testRound1ProtocolUnitsPipeliningSelfWriteAndLocks();
    void testTakeoverApprovalUsesLiveMasksForMaskStack();
    void testStepListShowsTheWholeOutcomeInEveryLanguage();
    void testMouseStrokeIsKeptWhenThePromptOpens();
    void testExportBusyRefusalShowsNoticeInStatusBar();
    void testRasterWhiteBalanceModesAndMasterRecipeLock();
    void testDiffKelvinTargetDisambiguationOnRasterAndRaw();
};

void AgentTakeoverTests::testUdsDiscoveryPermissionsStaleSweeperAndAuth() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-ag-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString dataDir = QDir(tmp.path()).filePath(QStringLiteral("data"));
    const QString ipcDir = QDir(tmp.path()).filePath(QStringLiteral("ipc"));
    QVERIFY(QDir().mkpath(ipcDir));
    ::chmod(ipcDir.toUtf8().constData(), 0700);

    // Plant stale discovery + real orphan AF_UNIX socket for dead PID
    const QString staleSock = QDir(ipcDir).filePath(QStringLiteral("rawlab-agent-v1-99999999-stale.sock"));
    {
        const int sfd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        QVERIFY(sfd >= 0);
        struct sockaddr_un saddr {};
        saddr.sun_family = AF_UNIX;
        const QByteArray sb = staleSock.toUtf8();
        std::memcpy(saddr.sun_path, sb.constData(), static_cast<size_t>(sb.size()));
        QCOMPARE(::bind(sfd, reinterpret_cast<struct sockaddr*>(&saddr),
                        static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + sb.size() + 1u)), 0);
        ::close(sfd);
    }
    const QString staleJson = QDir(ipcDir).filePath(QStringLiteral("window-stale.json"));
    {
        QJsonObject s;
        s.insert(QStringLiteral("version"), 1);
        s.insert(QStringLiteral("pid"), 99999999);
        s.insert(QStringLiteral("endpoint"), staleSock);
        s.insert(QStringLiteral("token"), QString(40, QLatin1Char('a')));
        s.insert(QStringLiteral("window_id"), QStringLiteral("stale"));
        s.insert(QStringLiteral("active_photo_path"), QJsonValue::Null);
        s.insert(QStringLiteral("started_at_ms"), 1765800000000LL);
        QFile f(staleJson);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QJsonDocument(s).toJson(QJsonDocument::Compact));
        ::chmod(staleJson.toUtf8().constData(), 0600);
    }

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(dataDir);
    QVERIFY(ctrl.agent() != nullptr);
    QVERIFY(ctrl.agent()->startIpcServer(ipcDir, QStringLiteral("win-01")));
    QVERIFY(ctrl.agent()->ipcRunning());
    QVERIFY(!QFileInfo::exists(staleJson));
    QVERIFY(!QFileInfo::exists(staleSock));

    struct stat stDir {};
    QCOMPARE(::lstat(ipcDir.toUtf8().constData(), &stDir), 0);
    QCOMPARE(stDir.st_mode & 0777, mode_t(0700));

    const QString sockPath = ctrl.agent()->endpointPath();
    struct stat stSock {};
    QCOMPARE(::lstat(sockPath.toUtf8().constData(), &stSock), 0);
    QVERIFY(S_ISSOCK(stSock.st_mode));
    QCOMPARE(stSock.st_mode & 0777, mode_t(0600));

    const QString discPath = QDir(ipcDir).filePath(QStringLiteral("window-win-01.json"));
    const QString activePath = QDir(ipcDir).filePath(QStringLiteral("active.json"));
    for (const QString& p : {discPath, activePath}) {
        struct stat stFile {};
        QCOMPARE(::lstat(p.toUtf8().constData(), &stFile), 0);
        QVERIFY(S_ISREG(stFile.st_mode));
        QCOMPARE(stFile.st_mode & 0777, mode_t(0600));
        QFile f(p);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(obj.value(QStringLiteral("version")).toInt(), 1);
        QCOMPARE(obj.value(QStringLiteral("pid")).toVariant().toLongLong(), static_cast<qint64>(::getpid()));
        QCOMPARE(obj.value(QStringLiteral("endpoint")).toString(), sockPath);
        QVERIFY(obj.value(QStringLiteral("token")).toString().size() >= 32);
        QCOMPARE(obj.value(QStringLiteral("window_id")).toString(), QStringLiteral("win-01"));
        QVERIFY(obj.contains(QStringLiteral("active_photo_path")));
        QVERIFY(obj.value(QStringLiteral("started_at_ms")).toVariant().toLongLong() > 0);
    }

    // 0-byte liveness probe (mirrors ipc_client._probe_endpoint)
    {
        const int probeFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        QVERIFY(probeFd >= 0);
        struct sockaddr_un addr {};
        addr.sun_family = AF_UNIX;
        const QByteArray s = sockPath.toUtf8();
        std::memcpy(addr.sun_path, s.constData(), static_cast<size_t>(s.size()));
        QCOMPARE(::connect(probeFd, reinterpret_cast<struct sockaddr*>(&addr),
                           static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + s.size() + 1u)), 0);
        ::close(probeFd);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }

    const QString token = ctrl.agent()->bearerToken();
    const QJsonObject badAuth = callRpcPumpingEvents(sockPath, QStringLiteral("wrong-token"), QStringLiteral("capabilities"));
    QCOMPARE(badAuth.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32011);

    QJsonObject wrongWin;
    wrongWin.insert(QStringLiteral("window_id"), QStringLiteral("win-other"));
    const QJsonObject badWin = callRpcPumpingEvents(sockPath, token, QStringLiteral("capabilities"), wrongWin);
    QCOMPARE(badWin.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32004);

    const QJsonObject unknownMethod = callRpcPumpingEvents(sockPath, token, QStringLiteral("no_such_rpc"));
    QCOMPARE(unknownMethod.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32601);

    const QJsonObject caps = callRpcPumpingEvents(sockPath, token, QStringLiteral("capabilities"));
    const QJsonObject res = caps.value(QStringLiteral("result")).toObject();
    QCOMPARE(res.value(QStringLiteral("recipe_schema_version")).toInt(), 25);
    QCOMPARE(res.value(QStringLiteral("ipc_protocol_version")).toInt(), 1);
    QCOMPARE(res.value(QStringLiteral("total_parameters")).toInt(), 120);
    QCOMPARE(res.value(QStringLiteral("transferable_parameters")).toInt(), 117);
    QCOMPARE(res.value(QStringLiteral("local_only_parameters")).toInt(), 3);

    ctrl.agent()->setExternalTakeoverEnabled(false);
    QVERIFY(!ctrl.agent()->ipcRunning());
    QVERIFY(!QFileInfo::exists(discPath));
}

void AgentTakeoverTests::testFirstTakeoverConfirmationDenyTimeoutAllowAndStop() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-cf-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString dataDir = QDir(tmp.path()).filePath(QStringLiteral("data"));
    const QString ipcDir = QDir(tmp.path()).filePath(QStringLiteral("ipc"));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(dataDir);
    ctrl.openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u, 8000);
    QVERIFY(ctrl.agent()->startIpcServer(ipcDir, QStringLiteral("win-cf")));
    const QString sock = ctrl.agent()->endpointPath();
    const QString tok = ctrl.agent()->bearerToken();

    auto makeApplyParams = [](const QString& sid, double ev, const QString& note) {
        QJsonObject changes;
        changes.insert(QStringLiteral("light.exposure"), ev);
        QJsonObject prov;
        prov.insert(QStringLiteral("source_kind"), QStringLiteral("agent_mcp"));
        prov.insert(QStringLiteral("source_note"), note);
        QJsonObject p;
        p.insert(QStringLiteral("session_id"), sid);
        p.insert(QStringLiteral("mode"), QStringLiteral("diff"));
        p.insert(QStringLiteral("units"), QStringLiteral("ui"));
        p.insert(QStringLiteral("changes"), changes);
        p.insert(QStringLiteral("provenance"), prov);
        return p;
    };

    // Branch A: Deny -> -32010 user_revoked
    {
        auto fut = std::async(std::launch::async, [=] {
            return sendUdsRpc(sock, tok, QStringLiteral("apply_edits"), makeApplyParams(QStringLiteral("sess-deny"), 0.5, QStringLiteral("Deny test")), 10);
        });
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.agent()->confirmationPending(), 3000);
        ctrl.agent()->denyPendingTakeover();
        while (fut.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        const QJsonObject resp = fut.get();
        QCOMPARE(resp.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32010);
        QCOMPARE(resp.value(QStringLiteral("error")).toObject().value(QStringLiteral("data")).toObject().value(QStringLiteral("reason")).toString(), QStringLiteral("user_revoked"));
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-5);
        QVERIFY(!ctrl.agent()->takeoverLocked());
    }

    // Branch B: Timeout -> -32010 user_revoked
    {
        ctrl.agent()->setConfirmTimeoutMsForTest(120);
        const QJsonObject resp = callRpcPumpingEvents(
            sock, tok, QStringLiteral("apply_edits"),
            makeApplyParams(QStringLiteral("sess-timeout"), 0.5, QStringLiteral("Timeout test")), 11
        );
        QCOMPARE(resp.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32010);
        QCOMPARE(resp.value(QStringLiteral("error")).toObject().value(QStringLiteral("data")).toObject().value(QStringLiteral("reason")).toString(), QStringLiteral("user_revoked"));
        ctrl.agent()->setConfirmTimeoutMsForTest(60000);
    }

    // Branch C: Allow -> locks UI; 2nd call passes without modal; competing session -> -32015 busy; Stop -> -32010
    {
        auto fut = std::async(std::launch::async, [=] {
            return sendUdsRpc(sock, tok, QStringLiteral("apply_edits"), makeApplyParams(QStringLiteral("sess-ok"), 0.6, QStringLiteral("Lift exposure")), 12);
        });
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.agent()->confirmationPending(), 3000);
        ctrl.agent()->allowPendingTakeover();
        while (fut.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        const QJsonObject resp1 = fut.get();
        QVERIFY(resp1.value(QStringLiteral("result")).toObject().value(QStringLiteral("applied")).toBool());
        QVERIFY(ctrl.agent()->takeoverLocked());
        QVERIFY(!ctrl.localTools()->subject()->canSelect());
        QVERIFY(std::abs(ctrl.exposureEv() - 0.6) < 1e-4);

        const QJsonObject resp2 = callRpcPumpingEvents(
            sock, tok, QStringLiteral("apply_edits"),
            makeApplyParams(QStringLiteral("sess-ok"), 0.2, QStringLiteral("Fine tune")), 13
        );
        QVERIFY(resp2.value(QStringLiteral("result")).toObject().value(QStringLiteral("applied")).toBool());
        QVERIFY(std::abs(ctrl.exposureEv() - 0.8) < 1e-4);

        const QJsonObject busyResp = callRpcPumpingEvents(
            sock, tok, QStringLiteral("apply_edits"),
            makeApplyParams(QStringLiteral("sess-intruder"), 0.1, QStringLiteral("Intruder")), 14
        );
        QCOMPARE(busyResp.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32015);

        ctrl.agent()->stopActiveTakeover();
        QVERIFY(!ctrl.agent()->takeoverLocked());
        QTRY_VERIFY(ctrl.localTools()->subject()->canSelect());
        QVERIFY(ctrl.agent()->recentBannerVisible());
        const QJsonObject afterStop = callRpcPumpingEvents(
            sock, tok, QStringLiteral("apply_edits"),
            makeApplyParams(QStringLiteral("sess-ok"), 0.1, QStringLiteral("After stop")), 15
        );
        QCOMPARE(afterStop.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32010);
    }
}

void AgentTakeoverTests::testGuardrailsSnapshotsProvenanceAndAtomicUndo() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-gd-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString dataDir = QDir(tmp.path()).filePath(QStringLiteral("data"));
    const QString ipcDir = QDir(tmp.path()).filePath(QStringLiteral("ipc"));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(dataDir);
    ctrl.openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u, 8000);
    QVERIFY(ctrl.agent()->startIpcServer(ipcDir, QStringLiteral("win-gd")));
    const QString sock = ctrl.agent()->endpointPath();
    const QString tok = ctrl.agent()->bearerToken();

    QObject::connect(ctrl.agent(), &rawlab::AgentController::stateChanged, &ctrl, [&] {
        if (ctrl.agent()->confirmationPending()) {
            ctrl.agent()->allowPendingTakeover();
        }
    });

    auto buildReq = [](const QString& sid, const QJsonObject& changes, bool confirmJump, const QString& note) {
        QJsonObject prov;
        prov.insert(QStringLiteral("source_kind"), QStringLiteral("agent_cli"));
        prov.insert(QStringLiteral("source_note"), note);
        QJsonObject p;
        p.insert(QStringLiteral("session_id"), sid);
        p.insert(QStringLiteral("mode"), QStringLiteral("diff"));
        p.insert(QStringLiteral("units"), QStringLiteral("ui"));
        p.insert(QStringLiteral("changes"), changes);
        p.insert(QStringLiteral("confirm_large_jump"), confirmJump);
        p.insert(QStringLiteral("provenance"), prov);
        return p;
    };

    // Large jump guardrail (-32013) without confirm_large_jump
    QJsonObject jumpChanges;
    jumpChanges.insert(QStringLiteral("light.exposure"), 2.5);
    const QJsonObject jumpBlocked = callRpcPumpingEvents(
        sock, tok, QStringLiteral("apply_edits"), buildReq(QStringLiteral("sess-g"), jumpChanges, false, QStringLiteral("Big jump")), 20
    );
    QCOMPARE(jumpBlocked.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32013);
    QVERIFY(std::abs(ctrl.exposureEv()) < 1e-5);

    // Confirm large jump + out-of-range clamp on shadows (> 100)
    QJsonObject clampChanges;
    clampChanges.insert(QStringLiteral("light.exposure"), 2.4);
    clampChanges.insert(QStringLiteral("light.shadows"), 150.0);
    const QJsonObject firstOk = callRpcPumpingEvents(
        sock, tok, QStringLiteral("apply_edits"), buildReq(QStringLiteral("sess-g"), clampChanges, true, QStringLiteral("Backlit recovery")), 21
    );
    const QJsonObject r1 = firstOk.value(QStringLiteral("result")).toObject();
    QVERIFY(r1.value(QStringLiteral("applied")).toBool());
    const QString snapId1 = r1.value(QStringLiteral("baseline_snapshot_id")).toString();
    QVERIFY(!snapId1.isEmpty());
    QVERIFY(r1.value(QStringLiteral("clamped_fields")).toArray().contains(QStringLiteral("light.shadows")));
    QVERIFY(std::abs(ctrl.exposureEv() - 2.4) < 1e-4);
    QVERIFY(std::abs(ctrl.shadows() - 1.0) < 1e-4);

    // Second apply in same session reuses exact same pre-session baseline snapshot
    QJsonObject secondChanges;
    secondChanges.insert(QStringLiteral("color.vibrance"), 25.0);
    secondChanges.insert(QStringLiteral("light.contrast"), 15.0);
    const QJsonObject secondOk = callRpcPumpingEvents(
        sock, tok, QStringLiteral("apply_edits"), buildReq(QStringLiteral("sess-g"), secondChanges, false, QStringLiteral("Color polish")), 22
    );
    const QJsonObject r2 = secondOk.value(QStringLiteral("result")).toObject();
    QCOMPARE(r2.value(QStringLiteral("baseline_snapshot_id")).toString(), snapId1);

    // Verify provenance persisted in edits.db
    rawlab::EditStoreBridge storeCheck;
    storeCheck.setDataDir(dataDir);
    rawlab::EditProvenanceRecord provRec;
    QVERIFY(storeCheck.readPhotoProvenance(fixtureDngPath(), provRec));
    QCOMPARE(provRec.sourceKind, QStringLiteral("agent_cli"));
    QCOMPARE(provRec.sourceNote, QStringLiteral("Color polish"));

    // Release -> unlocks UI and shows recent baseline banner
    QJsonObject relParams;
    relParams.insert(QStringLiteral("session_id"), QStringLiteral("sess-g"));
    const QJsonObject relResp = callRpcPumpingEvents(sock, tok, QStringLiteral("release"), relParams, 23);
    QVERIFY(relResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("released")).toBool());
    QVERIFY(!ctrl.agent()->takeoverLocked());
    QVERIFY(ctrl.agent()->recentBannerVisible());

    // Single atomic undo reverts both vibrance & contrast from step 2
    ctrl.undo();
    QVERIFY(std::abs(ctrl.vibrance()) < 1e-4);
    QVERIFY(std::abs(ctrl.contrast()) < 1e-4);
    QVERIFY(std::abs(ctrl.exposureEv() - 2.4) < 1e-4);

    // Restore pre-agent baseline restores neutral state (exposure 0, shadows 0)
    QVERIFY(ctrl.agent()->restoreBeforeAgentEdit());
    QVERIFY(std::abs(ctrl.exposureEv()) < 1e-4);
    QVERIFY(std::abs(ctrl.shadows()) < 1e-4);
}

// 普通 X3F 显影不支持 AI。快照存在各客户端共用的数据库里，里面两者并存时，恢复不能把 AI 打开。
void AgentTakeoverTests::testRestoringTheBaselineKeepsAiOffForNormalX3f() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-x3-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString photo = QDir(tmp.path()).filePath(QStringLiteral("a.x3f"));
    QVERIFY(QFile::copy(fixtureDngPath(), photo));
    rawlab::DarkroomState saved;
    saved.params.x3fMode = SONY2FUJI_X3F_NORMAL;
    saved.params.exposureEv = 0.3f;
    rawlab::EditStoreBridge store;
    store.setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data")));
    QVERIFY(store.savePhotoEdit(photo, saved, false));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(store.dataDir());
    ctrl.openFile(photo);
    QCOMPARE(ctrl.x3fMode(), static_cast<int>(SONY2FUJI_X3F_NORMAL));
    QVERIFY(!ctrl.ai()->active());
    QVERIFY(ctrl.agent()->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc")), QStringLiteral("win-x3")));
    QObject::connect(ctrl.agent(), &rawlab::AgentController::stateChanged, &ctrl, [&ctrl] {
        if (ctrl.agent()->confirmationPending()) ctrl.agent()->allowPendingTakeover();
    });
    const QJsonObject applied = callRpcPumpingEvents(
        ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("apply_edits"),
        QJsonObject{
            {QStringLiteral("session_id"), QStringLiteral("sess-x3")},
            {QStringLiteral("mode"), QStringLiteral("diff")},
            {QStringLiteral("units"), QStringLiteral("ui")},
            {QStringLiteral("changes"), QJsonObject{{QStringLiteral("light.contrast"), 15.0}}},
            {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_cli")},
                                                       {QStringLiteral("source_note"), QStringLiteral("Contrast")}}},
        }, 40
    );
    const QJsonObject result = applied.value(QStringLiteral("result")).toObject();
    QVERIFY2(result.value(QStringLiteral("applied")).toBool(), QJsonDocument(applied).toJson().constData());
    ctrl.agent()->stopActiveTakeover();

    // 用同一个编号换成 AI 开着的快照。
    const QByteArray snapshotId = result.value(QStringLiteral("baseline_snapshot_id")).toString().toUtf8();
    sony2fuji_store* native = nullptr;
    QCOMPARE(sony2fuji_store_open(store.dataDir().toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &native), SONY2FUJI_STATUS_OK);
    int32_t count = 0;
    sony2fuji_blob blob{};
    QCOMPARE(sony2fuji_edits_snapshots_get(native, snapshotId.constData(), &count, &blob), SONY2FUJI_STATUS_OK);
    const QJsonObject snapshot = QJsonDocument::fromJson(QByteArray(static_cast<const char*>(blob.data), qsizetype(blob.size_bytes))).object();
    sony2fuji_release_blob(&blob);
    QJsonObject payload = snapshot.value(QStringLiteral("payload")).toObject();
    QJsonObject settings = payload.value(QStringLiteral("settings")).toObject();
    QCOMPARE(settings.value(QStringLiteral("aiDenoiseEnabled")), QJsonValue(false));
    settings.insert(QStringLiteral("aiDenoiseEnabled"), true);
    payload.insert(QStringLiteral("settings"), settings);
    const QByteArray rewritten = QJsonDocument(QJsonObject{
        {QStringLiteral("photo_key"), snapshot.value(QStringLiteral("photo_key"))},
        {QStringLiteral("rendition"), QStringLiteral("sdr")},
        {QStringLiteral("name"), snapshot.value(QStringLiteral("name"))},
        {QStringLiteral("snapshot_id"), QString::fromUtf8(snapshotId)},
        {QStringLiteral("payload"), payload},
    }).toJson();
    QCOMPARE(sony2fuji_edits_snapshots_delete(native, snapshotId.constData(), &count), SONY2FUJI_STATUS_OK);
    QCOMPARE(sony2fuji_edits_snapshots_create(native, rewritten.constData(), &blob), SONY2FUJI_STATUS_OK);
    sony2fuji_release_blob(&blob);
    sony2fuji_store_close(native);

    QVERIFY(ctrl.agent()->restoreBeforeAgentEdit());
    QVERIFY(std::abs(ctrl.contrast()) < 1e-4);
    QVERIFY(std::abs(ctrl.exposureEv() - 0.3) < 1e-4);
    QCOMPARE(ctrl.x3fMode(), static_cast<int>(SONY2FUJI_X3F_NORMAL));
    QVERIFY(!ctrl.ai()->active());
}

void AgentTakeoverTests::testZeroWritePreviewAndSingleSourceScopesFixtures() {
    // Part 1: Verify all 9 canonical cases of Shared/fixtures/agent-scope-metrics-v1.json via sony2fuji_derive_agent_scopes
    QFile fixFile(QDir(repoRootPath()).filePath(QStringLiteral("Shared/fixtures/agent-scope-metrics-v1.json")));
    QVERIFY(fixFile.open(QIODevice::ReadOnly));
    const QJsonArray cases = QJsonDocument::fromJson(fixFile.readAll()).object().value(QStringLiteral("cases")).toArray();
    QVERIFY(cases.size() >= 9);

    for (const QJsonValue& cv : cases) {
        const QJsonObject c = cv.toObject();
        const QJsonObject d = c.value(QStringLiteral("diagnosis")).toObject();
        sony2fuji_bsh_diagnosis diag{};
        diag.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION;
        diag.struct_size = sizeof(diag);
        diag.white_blowout_pct = static_cast<float>(d.value(QStringLiteral("white_blowout_pct")).toDouble());
        diag.channel_clip_high_any_pct = static_cast<float>(d.value(QStringLiteral("channel_clip_high_any_pct")).toDouble());
        diag.shadow_crush_pct = static_cast<float>(d.value(QStringLiteral("shadow_crush_pct")).toDouble());
        diag.melting_saturation_pct = static_cast<float>(d.value(QStringLiteral("melting_saturation_pct")).toDouble());
        diag.mean_luma_0_1 = static_cast<float>(d.value(QStringLiteral("mean_luma_0_1")).toDouble());
        const QJsonObject ho = d.value(QStringLiteral("hsl_orange")).toObject();
        auto& o = diag.hsl_channels[SONY2FUJI_HSL_CHANNEL_ORANGE];
        o.active = ho.value(QStringLiteral("active")).toInt();
        o.coverage_pct = static_cast<float>(ho.value(QStringLiteral("coverage_pct")).toDouble());
        o.mean_hue_deg = static_cast<float>(ho.value(QStringLiteral("mean_hue_deg")).toDouble());
        o.mean_sat_pct = static_cast<float>(ho.value(QStringLiteral("mean_sat_pct")).toDouble());
        o.mean_brightness_pct = static_cast<float>(ho.value(QStringLiteral("mean_brightness_pct")).toDouble());

        std::vector<sony2fuji_agent_anchor_sample> anchors;
        for (const QJsonValue& av : c.value(QStringLiteral("anchors")).toArray()) {
            const QJsonObject ao = av.toObject();
            sony2fuji_agent_anchor_sample s{};
            s.hue_deg = ao.value(QStringLiteral("hue_deg")).toDouble();
            s.saturation_pct = ao.value(QStringLiteral("saturation_pct")).toDouble();
            s.brightness_pct = ao.value(QStringLiteral("brightness_pct")).toDouble();
            s.luma = ao.value(QStringLiteral("luma")).toDouble();
            s.is_skin = (ao.value(QStringLiteral("kind")).toString() == QStringLiteral("skin")) ? 1 : 0;
            anchors.push_back(s);
        }

        std::array<uint32_t, 768> rgbBins{};
        const uint32_t* binsPtr = nullptr;
        if (c.value(QStringLiteral("rgb_bins")).isObject()) {
            const QJsonObject rb = c.value(QStringLiteral("rgb_bins")).toObject();
            const char* chKeys[3] = {"r", "g", "b"};
            for (int ch = 0; ch < 3; ++ch) {
                const QJsonObject m = rb.value(QLatin1String(chKeys[ch])).toObject();
                for (auto it = m.constBegin(); it != m.constEnd(); ++it) {
                    const int idx = it.key().toInt();
                    if (idx >= 0 && idx < 256) rgbBins[ch * 256 + idx] = static_cast<uint32_t>(it.value().toInt());
                }
            }
            binsPtr = rgbBins.data();
        }

        sony2fuji_agent_scopes outScopes{};
        outScopes.version = SONY2FUJI_AGENT_SCOPES_VERSION;
        outScopes.struct_size = sizeof(outScopes);
        QCOMPARE(
            sony2fuji_derive_agent_scopes(
                &diag,
                anchors.empty() ? nullptr : anchors.data(),
                static_cast<uint32_t>(anchors.size()),
                binsPtr,
                &outScopes
            ),
            SONY2FUJI_STATUS_OK
        );

        const QJsonObject actual = rawlab::AgentScopesHelper::serializeDerivedScopes(outScopes, true, true, nullptr);
        const QJsonObject exp = c.value(QStringLiteral("expected")).toObject();
        QVERIFY(std::abs(actual.value(QStringLiteral("highlight_clip_pct")).toDouble() - exp.value(QStringLiteral("highlight_clip_pct")).toDouble()) < 1e-4);
        QVERIFY(std::abs(actual.value(QStringLiteral("channel_clip_high_any_pct")).toDouble() - exp.value(QStringLiteral("channel_clip_high_any_pct")).toDouble()) < 1e-4);
        QVERIFY(std::abs(actual.value(QStringLiteral("shadow_clip_pct")).toDouble() - exp.value(QStringLiteral("shadow_clip_pct")).toDouble()) < 1e-4);
        QVERIFY(std::abs(actual.value(QStringLiteral("oversat_pct")).toDouble() - exp.value(QStringLiteral("oversat_pct")).toDouble()) < 1e-4);
        QVERIFY(std::abs(actual.value(QStringLiteral("luma_mean")).toDouble() - exp.value(QStringLiteral("luma_mean")).toDouble()) < 1e-4);
        const QJsonObject actSkin = actual.value(QStringLiteral("skin_anchor")).toObject();
        const QJsonObject expSkin = exp.value(QStringLiteral("skin_anchor")).toObject();
        QCOMPARE(actSkin.value(QStringLiteral("detected")).toBool(), expSkin.value(QStringLiteral("detected")).toBool());
        QCOMPARE(actSkin.value(QStringLiteral("source")).toString(), expSkin.value(QStringLiteral("source")).toString());
        QCOMPARE(actSkin.value(QStringLiteral("anchor_index")).toInt(), expSkin.value(QStringLiteral("anchor_index")).toInt());
        QCOMPARE(actSkin.value(QStringLiteral("in_target_window")).toBool(), expSkin.value(QStringLiteral("in_target_window")).toBool());
        for (const char* k : {"hue_deg", "saturation_pct", "lightness_pct", "luma"}) {
            const QString ks = QLatin1String(k);
            if (expSkin.value(ks).isNull()) QVERIFY(actSkin.value(ks).isNull());
            else QVERIFY(std::abs(actSkin.value(ks).toDouble() - expSkin.value(ks).toDouble()) < 1e-3);
        }
        const QJsonObject expHist = exp.value(QStringLiteral("histogram")).toObject();
        const QJsonArray actHist = actual.value(QStringLiteral("histogram")).toArray();
        QCOMPARE(actHist.size(), expHist.value(QStringLiteral("bin_count")).toInt());
        const QJsonObject nz = expHist.value(QStringLiteral("nonzero")).toObject();
        for (int b = 0; b < actHist.size(); ++b) {
            const QString bk = QString::number(b);
            QCOMPARE(actHist.at(b).toInt(), nz.contains(bk) ? nz.value(bk).toInt() : 0);
        }
    }

    // Verify norm_x/norm_y anchor parsing & caller anchor_index remapping after skipping invalid index 0
    {
        QImage skinImg(32, 32, QImage::Format_RGBA8888);
        skinImg.fill(QColor(215, 165, 130));
        QJsonObject badAnchor{{QStringLiteral("id"), QStringLiteral("missing")}, {QStringLiteral("kind"), QStringLiteral("skin")}};
        QJsonObject goodAnchor{{QStringLiteral("norm_x"), 0.5}, {QStringLiteral("norm_y"), 0.5}, {QStringLiteral("kind"), QStringLiteral("skin")}};
        QJsonObject p{{QStringLiteral("anchors"), QJsonArray{badAnchor, goodAnchor}}};
        const QJsonObject remapped = rawlab::AgentScopesHelper::analyzeImageScopes(skinImg, nullptr, p, QStringLiteral("win-remap"));
        QCOMPARE(remapped.value(QStringLiteral("skin_anchor")).toObject().value(QStringLiteral("anchor_index")).toInt(), 1);
    }

    // Part 2: Zero-write render_preview + live get_scopes
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-pv-XXXXXX"));
    QVERIFY(tmp.isValid());
    rawlab::DevelopController ctrl;
    ctrl.setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data")));
    ctrl.openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u, 8000);
    QVERIFY(ctrl.agent()->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc")), QStringLiteral("win-pv")));

    QJsonObject ov;
    ov.insert(QStringLiteral("light.exposure"), 1.2);
    QJsonObject pvParams;
    pvParams.insert(QStringLiteral("adjustments_override"), ov);
    pvParams.insert(QStringLiteral("max_edge_px"), 320);
    pvParams.insert(QStringLiteral("format"), QStringLiteral("jpeg"));

    const QJsonObject pvResp = callRpcPumpingEvents(
        ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("render_preview"), pvParams, 30
    );
    const QJsonObject pvRes = pvResp.value(QStringLiteral("result")).toObject();
    QVERIFY(pvRes.value(QStringLiteral("zero_write")).toBool());
    const QByteArray jpgBytes = QByteArray::fromBase64(pvRes.value(QStringLiteral("image_base64")).toString().toLatin1());
    const QImage decoded = QImage::fromData(jpgBytes, "JPEG");
    QVERIFY(!decoded.isNull());
    QCOMPARE(decoded.width(), pvRes.value(QStringLiteral("width")).toInt());
    QVERIFY(pvRes.value(QStringLiteral("scopes")).toObject().contains(QStringLiteral("luma_mean")));
    // Verify zero mutation to live state & history
    QVERIFY(std::abs(ctrl.exposureEv()) < 1e-5);
    QVERIFY(!ctrl.canUndo());

    const QJsonObject scResp = callRpcPumpingEvents(
        ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("get_scopes"), {}, 31
    );
    const QJsonObject scRes = scResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(scRes.value(QStringLiteral("histogram")).toArray().size(), 256);
    QVERIFY(!scRes.contains(QStringLiteral("ai_denoise_applied")));

    // 带增益图的 HDR 照片走同一条临时渲染路径，用其中的 SDR 图像。
    ctrl.openFile(QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/hdr/chart-iso-gainmap.heic"));
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u, 8000);
    const QJsonObject hdrPreview = callRpcPumpingEvents(
        ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("render_preview"), pvParams, 32
    ).value(QStringLiteral("result")).toObject();
    QCOMPARE(hdrPreview.value(QStringLiteral("width")).toInt(), 128);
    QVERIFY(hdrPreview.value(QStringLiteral("scopes")).toObject().contains(QStringLiteral("luma_mean")));

    // 照片要求 AI 但编辑器里还没有画面时，统计来自没有 AI 的临时渲染，要告诉 Agent。
    rawlab::DarkroomState withAi;
    withAi.params.aiDenoiseEnabled = true;
    rawlab::EditStoreBridge store;
    store.setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data-ai")));
    QVERIFY(store.savePhotoEdit(fixtureDngPath(), withAi, false));
    rawlab::DevelopController aiCtrl;
    aiCtrl.setDataDir(store.dataDir());
    aiCtrl.openFile(fixtureDngPath());
    QVERIFY(aiCtrl.ai()->previewBlocked());
    QVERIFY(aiCtrl.agent()->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc-ai")), QStringLiteral("win-ai")));
    const QJsonObject aiScopes = callRpcPumpingEvents(
        aiCtrl.agent()->endpointPath(), aiCtrl.agent()->bearerToken(), QStringLiteral("get_scopes"), {}, 32
    ).value(QStringLiteral("result")).toObject();
    QCOMPARE(aiScopes.value(QStringLiteral("histogram")).toArray().size(), 256);
    QCOMPARE(aiScopes.value(QStringLiteral("ai_denoise_applied")), QJsonValue(false));

    // 规则 6：一次编辑同时给两份非 null 蒙版列表时，render_preview 报错，apply_edits 拒绝蒙版部分并回报 multiple_lists。
    const auto previewImage = [&](const QJsonObject& override, int id) {
        return callRpcPumpingEvents(ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("render_preview"), QJsonObject{
            {QStringLiteral("max_edge_px"), 128}, {QStringLiteral("adjustments_override"), override}
        }, id);
    };
    const auto darken = [](double centerX) {
        return QJsonDocument::fromJson(QStringLiteral(R"([{"id":"a","components":[{"id":"b","kind":"radial_gradient","op":"add",
            "radial":{"center":{"x":%1,"y":0.5},"radius_x":0.2,"radius_y":0.2}}],"adjustments":{"exposure_ev":-3}}])").arg(centerX).toUtf8()).array();
    };
    const QJsonObject nested{{QStringLiteral("changes"), QJsonObject{{QStringLiteral("mask_stack"), darken(0.25)}}}};
    QJsonObject nestedAndOuter = nested;
    nestedAndOuter.insert(QStringLiteral("mask_stack"), darken(0.75));
    const QString nestedImage = previewImage(nested, 40).value(QStringLiteral("result"))[QStringLiteral("image_base64")].toString();
    QVERIFY(!nestedImage.isEmpty());
    QVERIFY(nestedImage != previewImage(QJsonObject{{QStringLiteral("mask_stack"), darken(0.75)}}, 41).value(QStringLiteral("result"))[QStringLiteral("image_base64")].toString());
    QVERIFY(previewImage(nestedAndOuter, 42).value(QStringLiteral("error"))[QStringLiteral("message")].toString().contains(QStringLiteral("multiple_lists")));
    const QJsonObject flat{{QStringLiteral("local_masks"), darken(0.75)}, {QStringLiteral("mask_stack"), darken(0.25)}};
    QVERIFY(previewImage(flat, 43).value(QStringLiteral("error"))[QStringLiteral("message")].toString().contains(QStringLiteral("multiple_lists")));
    // 规则 5：null 是无害空操作，render_preview 正常渲染其余调整。
    QVERIFY(!previewImage(QJsonObject{{QStringLiteral("mask_stack"), QJsonValue::Null}, {QStringLiteral("light.exposure"), 1.0}}, 44)
                 .value(QStringLiteral("result"))[QStringLiteral("image_base64")].toString().isEmpty());

    // 照片有图像蒙版时，预览接受按差异合并的蒙版；接受不了的要报错，不能回一张没改过的画面。
    rawlab::DarkroomState withMask;
    withMask.params.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonDocument::fromJson(R"({"layers":[{"id":"subject",
        "components":[{"id":"person","kind":"raster","op":"add","raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA"}}],
        "adjustments":{"exposure_ev":0.5}}]})").object());
    rawlab::EditStoreBridge maskStore;
    maskStore.setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data-mask")));
    QVERIFY(maskStore.savePhotoEdit(fixtureDngPath(), withMask, false));
    rawlab::DevelopController maskCtrl;
    maskCtrl.setDataDir(maskStore.dataDir());
    maskCtrl.openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(maskCtrl.settledEpoch() > 0u, 8000);
    QVERIFY(maskCtrl.agent()->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc-mask")), QStringLiteral("win-mask")));
    int requestId = 33;
    const auto preview = [&](const char* component) {
        const QJsonArray masks = QJsonDocument::fromJson(
            QByteArray(R"([{"id":"subject","components":[{"id":"person","kind":"raster"}]},{"id":"a","components":[)") + component + "]}]").array();
        return callRpcPumpingEvents(maskCtrl.agent()->endpointPath(), maskCtrl.agent()->bearerToken(), QStringLiteral("render_preview"), QJsonObject{
            {QStringLiteral("max_edge_px"), 128}, {QStringLiteral("adjustments_override"), QJsonObject{{QStringLiteral("mask_stack"), masks}}}
        }, requestId++);
    };
    const QJsonObject shown = preview(R"({"kind":"radial_gradient"})");
    QVERIFY2(!shown.value(QStringLiteral("result"))[QStringLiteral("image_base64")].toString().isEmpty(), QJsonDocument(shown).toJson().left(300).constData());
    const QJsonObject refusedPreview = preview(R"({"id":"cat","kind":"raster"})");
    QVERIFY(!refusedPreview.contains(QStringLiteral("result")));
    QVERIFY(refusedPreview.value(QStringLiteral("error"))[QStringLiteral("message")].toString().contains(QStringLiteral("raster_mismatch")));

    // changes 和 mask_stack 各带一份非 null 蒙版列表时：render_preview 报错；apply_edits 跳过蒙版部分、回报 mask_edit 且零变化不建撤销步/基准快照。
    const QJsonArray listed = QJsonDocument::fromJson(R"([{"id":"subject","components":[{"id":"person","kind":"raster"}]}])").array();
    const QJsonArray sky = QJsonDocument::fromJson(R"([{"id":"sky","components":[{"id":"s","kind":"radial_gradient"}]}])").array();
    const QJsonObject twoLists{{QStringLiteral("changes"), QJsonObject{{QStringLiteral("local.masks"), listed}}}, {QStringLiteral("mask_stack"), sky}};
    QJsonObject applyParams = twoLists;
    applyParams.insert(QStringLiteral("session_id"), QStringLiteral("sess-two-lists"));
    applyParams.insert(QStringLiteral("provenance"), QJsonObject{
        {QStringLiteral("source_kind"), QStringLiteral("agent_mcp")}, {QStringLiteral("source_note"), QStringLiteral("two lists")}});
    QTimer allowTakeover;
    connect(&allowTakeover, &QTimer::timeout, this, [&] {
        if (maskCtrl.agent()->confirmationPending()) maskCtrl.agent()->allowPendingTakeover();
    });
    allowTakeover.start(20);
    const QJsonObject twoListsPreviewReply = callRpcPumpingEvents(
        maskCtrl.agent()->endpointPath(), maskCtrl.agent()->bearerToken(), QStringLiteral("render_preview"),
        QJsonObject{{QStringLiteral("adjustments_override"), twoLists}}, requestId++);
    QVERIFY2(twoListsPreviewReply.value(QStringLiteral("error"))[QStringLiteral("message")].toString().contains(QStringLiteral("multiple_lists")),
             QJsonDocument(twoListsPreviewReply).toJson().left(300).constData());

    const QJsonObject twoListsApplyReply = callRpcPumpingEvents(
        maskCtrl.agent()->endpointPath(), maskCtrl.agent()->bearerToken(), QStringLiteral("apply_edits"), applyParams, requestId++);
    const QJsonObject twoListsRes = twoListsApplyReply.value(QStringLiteral("result")).toObject();
    QVERIFY2(twoListsRes.value(QStringLiteral("applied")).toBool(), QJsonDocument(twoListsApplyReply).toJson().left(300).constData());
    QCOMPARE(twoListsRes.value(QStringLiteral("mask_edit")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("refused"));
    QCOMPARE(twoListsRes.value(QStringLiteral("mask_edit")).toObject().value(QStringLiteral("reason")).toString(), QStringLiteral("multiple_lists"));
    QVERIFY(twoListsRes.value(QStringLiteral("clamped_fields")).toArray().contains(QStringLiteral("local.masks")));
    QVERIFY(twoListsRes.value(QStringLiteral("baseline_snapshot_id")).isNull());
    QVERIFY(!maskCtrl.canUndo());

    // 改已有的图层要先读过蒙版。
    const auto readState = [&] {
        return callRpcPumpingEvents(maskCtrl.agent()->endpointPath(), maskCtrl.agent()->bearerToken(), QStringLiteral("get_state"), {}, requestId++)
            .value(QStringLiteral("result")).toObject();
    };
    QVERIFY(!readState().isEmpty());

    // 规则 7：把 get_state 原样发回零变化，不建撤销步也不建基准快照。
    QJsonObject echoParams{
        {QStringLiteral("session_id"), QStringLiteral("sess-two-lists")},
        {QStringLiteral("changes"), QJsonObject{}},
        {QStringLiteral("mask_stack"), listed},
        {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_mcp")}, {QStringLiteral("source_note"), QStringLiteral("echo")}}}
    };
    const QJsonObject echoRes = callRpcPumpingEvents(
        maskCtrl.agent()->endpointPath(), maskCtrl.agent()->bearerToken(), QStringLiteral("apply_edits"), echoParams, requestId++)
        .value(QStringLiteral("result")).toObject();
    QCOMPARE(echoRes.value(QStringLiteral("mask_edit")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("applied"));
    QCOMPARE(echoRes.value(QStringLiteral("mask_edit")).toObject().value(QStringLiteral("changed")).toInt(), 0);
    QVERIFY(echoRes.value(QStringLiteral("baseline_snapshot_id")).isNull());
    QVERIFY(!maskCtrl.canUndo());

    // 规则 6：蒙版被拒但同时有非蒙版调整时，只跳过蒙版部分、应用其余字段，并创建基准快照与 1 步撤销。
    QJsonObject partialParams{
        {QStringLiteral("session_id"), QStringLiteral("sess-two-lists")},
        {QStringLiteral("changes"), QJsonObject{{QStringLiteral("light.exposure"), 0.5}}},
        {QStringLiteral("mask_stack"), QJsonDocument::fromJson(R"([{"id":"subject","components":[{"id":"person","kind":"raster","raster":{"width":99}}]}])").array()},
        {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_mcp")}, {QStringLiteral("source_note"), QStringLiteral("partial")}}}
    };
    const QJsonObject partialRes = callRpcPumpingEvents(
        maskCtrl.agent()->endpointPath(), maskCtrl.agent()->bearerToken(), QStringLiteral("apply_edits"), partialParams, requestId++)
        .value(QStringLiteral("result")).toObject();
    QVERIFY(partialRes.value(QStringLiteral("applied")).toBool());
    QCOMPARE(partialRes.value(QStringLiteral("mask_edit")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("refused"));
    QCOMPARE(partialRes.value(QStringLiteral("mask_edit")).toObject().value(QStringLiteral("reason")).toString(), QStringLiteral("raster_mismatch"));
    QVERIFY(partialRes.value(QStringLiteral("clamped_fields")).toArray().contains(QStringLiteral("local.masks")));
    QVERIFY(partialRes.value(QStringLiteral("applied_fields")).toArray().contains(QStringLiteral("light.exposure")));
    QVERIFY(!partialRes.value(QStringLiteral("baseline_snapshot_id")).toString().isEmpty());
    QVERIFY(std::abs(maskCtrl.exposureEv() - 0.5) < 1e-4);
    QCOMPARE(maskCtrl.localTools()->layerCount(), 1);
    QVERIFY(maskCtrl.canUndo());
}

void AgentTakeoverTests::testLiveSony2fujiCliTakeoverQmlLockingAndSixLocaleL10n() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-e2e-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString dataDir = QDir(tmp.path()).filePath(QStringLiteral("data"));
    const QString ipcDir = QDir(tmp.path()).filePath(QStringLiteral("ipc"));

    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
    QVERIFY(!engine.rootObjects().isEmpty());
    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    QVERIFY(win != nullptr);
    auto* ctrl = win->property("controller").value<rawlab::DevelopController*>();
    QVERIFY(ctrl != nullptr);

    ctrl->setDataDir(dataDir);
    ctrl->openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() > 0u, 8000);
    QVERIFY(ctrl->agent()->startIpcServer(ipcDir, QStringLiteral("win-cli")));

    // Auto-approve confirmation modal during CLI roundtrip
    QObject::connect(ctrl->agent(), &rawlab::AgentController::stateChanged, ctrl, [ctrl] {
        if (ctrl->agent()->confirmationPending()) {
            ctrl->agent()->allowPendingTakeover();
        }
    });

    const QString cliBin = sony2fujiCliPath();
    QVERIFY2(QFileInfo::exists(cliBin), qPrintable(QStringLiteral("Missing sony2fuji binary: ") + cliBin));

    auto runCliPumping = [&](const QStringList& args, int* outExitCode = nullptr) -> QJsonObject {
        QProcess proc;
        proc.start(cliBin, args);
        if (!proc.waitForStarted(5000)) {
            if (outExitCode) *outExitCode = -1;
            return {};
        }
        while (proc.state() != QProcess::NotRunning) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            proc.waitForFinished(15);
        }
        const QByteArray stdoutData = proc.readAllStandardOutput();
        if (outExitCode) *outExitCode = proc.exitCode();
        if (proc.exitCode() != 0) {
            qWarning("sony2fuji failed (rc=%d): stdout=%s stderr=%s",
                     proc.exitCode(), stdoutData.constData(), proc.readAllStandardError().constData());
        }
        return QJsonDocument::fromJson(stdoutData).object();
    };

    int cliRc = -1;
    const QJsonObject cliCaps = runCliPumping({
        QStringLiteral("--takeover"), QStringLiteral("--method"), QStringLiteral("capabilities"),
        QStringLiteral("--ipc-dir"), ipcDir, QStringLiteral("--json")
    }, &cliRc);
    QCOMPARE(cliRc, 0);
    QVERIFY(cliCaps.value(QStringLiteral("ok")).toBool());
    QCOMPARE(cliCaps.value(QStringLiteral("result")).toObject().value(QStringLiteral("window_id")).toString(), QStringLiteral("win-cli"));

    const QString reqFile = QDir(tmp.path()).filePath(QStringLiteral("cli_apply.json"));
    {
        QJsonObject req;
        req.insert(QStringLiteral("session_id"), QStringLiteral("cli-e2e-1"));
        req.insert(QStringLiteral("mode"), QStringLiteral("diff"));
        req.insert(QStringLiteral("units"), QStringLiteral("ui"));
        QJsonObject ch;
        ch.insert(QStringLiteral("light.exposure"), 0.75);
        ch.insert(QStringLiteral("light.shadows"), 22.0);
        req.insert(QStringLiteral("changes"), ch);
        QFile f(reqFile);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QJsonDocument(req).toJson(QJsonDocument::Compact));
    }

    const QJsonObject cliApply = runCliPumping({
        QStringLiteral("--takeover"), QStringLiteral("--method"), QStringLiteral("apply_edits"),
        QStringLiteral("--ipc-dir"), ipcDir, QStringLiteral("--request"), reqFile,
        QStringLiteral("--source-note"), QStringLiteral("CLI live takeover check"), QStringLiteral("--json")
    }, &cliRc);
    QCOMPARE(cliRc, 0);
    QVERIFY(cliApply.value(QStringLiteral("ok")).toBool());
    QVERIFY(std::abs(ctrl->exposureEv() - 0.75) < 1e-4);
    QVERIFY(ctrl->agent()->takeoverLocked());

    // Verify Section 3.2 QML Control Locking Matrix while takeoverLocked == true
    auto* scrollObj = win->findChild<QQuickItem*>(QStringLiteral("inspectorAdjustmentsScroll"));
    auto* lockOverlay = win->findChild<QQuickItem*>(QStringLiteral("inspectorTakeoverLockOverlay"));
    auto* stopBtn = win->findChild<QQuickItem*>(QStringLiteral("stopAgentTakeoverButton"));
    auto* splitBtn = win->findChild<QQuickItem*>(QStringLiteral("splitCompareButton"));
    auto* clipBtn = win->findChild<QQuickItem*>(QStringLiteral("clippingButton"));
    auto* zoomBtn = win->findChild<QQuickItem*>(QStringLiteral("zoomButton"));
    QVERIFY(scrollObj && !scrollObj->isEnabled() && lockOverlay && lockOverlay->isVisible());
    QVERIFY(stopBtn && stopBtn->isVisible() && stopBtn->isEnabled());
    QVERIFY(splitBtn && splitBtn->isEnabled() && clipBtn && clipBtn->isEnabled() && zoomBtn && zoomBtn->isEnabled());
    auto* importJsonItem = win->findChild<QObject*>(QStringLiteral("importTransferJsonMenuItem"));
    auto* exportJsonItem = win->findChild<QObject*>(QStringLiteral("exportTransferJsonMenuItem"));
    QVERIFY(importJsonItem && !importJsonItem->property("enabled").toBool());
    QVERIFY(exportJsonItem && !exportJsonItem->property("enabled").toBool());
    QVERIFY(!ctrl->workflow()->exportTransferJsonToPath(tmp.filePath(QStringLiteral("blocked.json"))));
    QVERIFY(!ctrl->workflow()->importTransferJsonFromPath(tmp.filePath(QStringLiteral("blocked.json"))));

    // Release via CLI
    const QJsonObject cliRel = runCliPumping({
        QStringLiteral("--takeover"), QStringLiteral("--method"), QStringLiteral("release"),
        QStringLiteral("--ipc-dir"), ipcDir, QStringLiteral("--json")
    }, &cliRc);
    QCOMPARE(cliRc, 0);
    QVERIFY(cliRel.value(QStringLiteral("ok")).toBool() && !ctrl->agent()->takeoverLocked() && scrollObj->isEnabled());
    QVERIFY(importJsonItem->property("enabled").toBool() && exportJsonItem->property("enabled").toBool());

    // Live rawlab_mcp.ipc_client.IpcTakeoverClient roundtrip via Python3
    {
        const QString pyCode = QStringLiteral(
            "import json, sys; sys.path.insert(0, sys.argv[1]); from rawlab_mcp.ipc_client import IpcTakeoverClient; "
            "c = IpcTakeoverClient(ipc_dir=sys.argv[2]); caps, st, sc = c.capabilities(), c.get_state(), c.get_scopes(); "
            "print(json.dumps({'win': caps['window_id'], 'photo': st['photo_path'], 'bins': len(sc['histogram'])}))"
        );
        QProcess pyProc;
        pyProc.start(QStringLiteral("python3"), {QStringLiteral("-c"), pyCode, QDir(repoRootPath()).filePath(QStringLiteral("tools/mcp/src")), ipcDir});
        QVERIFY(pyProc.waitForStarted(5000));
        while (pyProc.state() != QProcess::NotRunning) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); pyProc.waitForFinished(15); }
        QCOMPARE(pyProc.exitCode(), 0);
        const QJsonObject mcpOut = QJsonDocument::fromJson(pyProc.readAllStandardOutput()).object();
        QCOMPARE(mcpOut.value(QStringLiteral("win")).toString(), QStringLiteral("win-cli"));
        QCOMPARE(mcpOut.value(QStringLiteral("photo")).toString(), fixtureDngPath());
        QCOMPARE(mcpOut.value(QStringLiteral("bins")).toInt(), 256);
    }

    // 6-locale L10n check: 0 CJK in en / de / fr / es
    const QStringList keys = {
        QStringLiteral("Agent 窗口接管"), QStringLiteral("允许外部 Agent 接管当前窗口？"),
        QStringLiteral("目标照片"), QStringLiteral("调色意图"), QStringLiteral("拒绝"),
        QStringLiteral("允许本次会话接管"), QStringLiteral("Agent 正在接管窗口"),
        QStringLiteral("Agent 已完成调色"), QStringLiteral("停止接管"), QStringLiteral("恢复接管前基准"),
        QStringLiteral("允许外部 Agent 窗口接管"), QStringLiteral("操作步骤记录"),
        QStringLiteral("Agent 接管期间调色参数已锁定（直方图与看图对比仍可用）"),
    };
    const QLocale origLocale;
    for (const QLocale::Language lang : {QLocale::English, QLocale::German, QLocale::French, QLocale::Spanish}) {
        QLocale::setDefault(QLocale(lang));
        for (const QString& k : keys) {
            QVERIFY2(!hasCjkChars(ctrl->trKey(k)), qPrintable(k));
        }
    }
    QLocale::setDefault(origLocale);
}

void AgentTakeoverTests::testRound1ProtocolUnitsPipeliningSelfWriteAndLocks() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-r1-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString dataDir = QDir(tmp.path()).filePath(QStringLiteral("data"));
    const QString ipcDir = QDir(tmp.path()).filePath(QStringLiteral("ipc"));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(dataDir);
    ctrl.openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u, 8000);
    QVERIFY(ctrl.agent()->startIpcServer(ipcDir, QStringLiteral("win-r1")));
    const QString sock = ctrl.agent()->endpointPath();
    const QString tok = ctrl.agent()->bearerToken();
    QObject::connect(ctrl.agent(), &rawlab::AgentController::stateChanged, &ctrl, [&] {
        if (ctrl.agent()->confirmationPending()) ctrl.agent()->allowPendingTakeover();
    });

    // 0. Missing provenance must synchronously return -32602 without hanging socket
    QJsonObject diffCh{{QStringLiteral("light.contrast"), 0.2}, {QStringLiteral("tone.black_point"), -15.0}, {QStringLiteral("effects.clarity"), 20.0}};
    QJsonObject noProvReq{{QStringLiteral("session_id"), QStringLiteral("s-r1")}, {QStringLiteral("mode"), QStringLiteral("diff")},
                          {QStringLiteral("units"), QStringLiteral("protocol")}, {QStringLiteral("changes"), diffCh}};
    QCOMPARE(callRpcPumpingEvents(sock, tok, QStringLiteral("apply_edits"), noProvReq, 39)
                 .value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32602);

    // 1. Protocol units diff (no -1.0 bug on contrast) + self-reload suppression across 2-step snapshot+save
    const QJsonObject prov{{QStringLiteral("source_kind"), QStringLiteral("agent_mcp")}, {QStringLiteral("source_note"), QStringLiteral("R1 test")}};
    QJsonObject diffReq = noProvReq;
    diffReq.insert(QStringLiteral("provenance"), prov);
    const QJsonObject r1 = callRpcPumpingEvents(sock, tok, QStringLiteral("apply_edits"), diffReq, 40);
    QVERIFY(r1.value(QStringLiteral("result")).toObject().value(QStringLiteral("applied")).toBool());
    QVERIFY(std::abs(ctrl.contrast() - 0.20) < 1e-4);
    QVERIFY(std::abs(ctrl.blackPoint() - (-0.15)) < 1e-4);
    QVERIFY(std::abs(ctrl.clarity() - 20.0) < 1e-4);
    QTest::qWait(350);
    QVERIFY(!ctrl.externalReloadBannerVisible());

    // 2. Protocol units absolute + unsupported local.hdr_camera_ai_enabled (-32012)
    QJsonObject absCh{{QStringLiteral("light.contrast"), 1.25}, {QStringLiteral("color.saturation"), 1.15}, {QStringLiteral("tone.white_point"), 12.0}};
    QJsonObject absReq{{QStringLiteral("session_id"), QStringLiteral("s-r1")}, {QStringLiteral("mode"), QStringLiteral("absolute")},
                       {QStringLiteral("units"), QStringLiteral("protocol")}, {QStringLiteral("changes"), absCh}, {QStringLiteral("provenance"), prov}};
    const QJsonObject r2 = callRpcPumpingEvents(sock, tok, QStringLiteral("apply_edits"), absReq, 41);
    QVERIFY(r2.value(QStringLiteral("result")).toObject().value(QStringLiteral("applied")).toBool());
    QVERIFY(std::abs(ctrl.contrast() - 0.25) < 1e-4);
    QVERIFY(std::abs(ctrl.saturation() - 0.15) < 1e-4);
    QVERIFY(std::abs(ctrl.whitePoint() - 0.12) < 1e-4);

    QJsonObject unsupReq{{QStringLiteral("session_id"), QStringLiteral("s-r1")}, {QStringLiteral("mode"), QStringLiteral("absolute")},
                         {QStringLiteral("changes"), QJsonObject{{QStringLiteral("local.hdr_camera_ai_enabled"), true}}}, {QStringLiteral("provenance"), prov}};
    QCOMPARE(callRpcPumpingEvents(sock, tok, QStringLiteral("apply_edits"), unsupReq, 42)
                 .value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32012);

    // 3. Section 3.2 C++ mutation locks while takeoverLocked == true
    QVERIFY(ctrl.agent()->takeoverLocked());
    ctrl.localTools()->setActiveTool(1);
    QCOMPARE(ctrl.localTools()->activeTool(), 0);
    ctrl.setCropToolActive(true);
    QVERIFY(!ctrl.cropToolActive());
    ctrl.selectLensProfile(QStringLiteral("blocked-lens-id"));
    QVERIFY(!ctrl.lensCorrectionState().value(QStringLiteral("manual")).toBool());
    QVERIFY(!ctrl.workflow()->togglePickFlag(false));
    QVERIFY(!ctrl.workflow()->toggleColorLabel(QStringLiteral("red"), false));
    QVERIFY(!ctrl.workflow()->saveCurrentAsPreset(QStringLiteral("BlockedPreset"), {}));

    // 3b. Truncated non-newline frame + EOF must reply -32600 and close FD cleanly (no FD leak/hang)
    auto truncFut = std::async(std::launch::async, [=] {
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return QByteArray();
        struct sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const QByteArray s = sock.toUtf8();
        std::memcpy(addr.sun_path, s.constData(), static_cast<size_t>(s.size()));
        if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
                      static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + s.size() + 1u)) != 0) {
            ::close(fd);
            return QByteArray();
        }
        struct timeval tv{3, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)::send(fd, "{", 1, MSG_NOSIGNAL);
        ::shutdown(fd, SHUT_WR);
        QByteArray out;
        char b[4096];
        while (true) {
            const ssize_t n = ::recv(fd, b, sizeof(b), 0);
            if (n <= 0) break;
            out.append(b, static_cast<qsizetype>(n));
        }
        ::close(fd);
        return out;
    });
    while (truncFut.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    const QJsonObject truncObj = QJsonDocument::fromJson(truncFut.get().trimmed()).object();
    QCOMPARE(truncObj.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32600);

    // 4. Pipelined NDJSON burst (220 requests on 1 socket) without recursion stack overflow
    auto pipeFut = std::async(std::launch::async, [=] {
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return 0;
        struct sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const QByteArray s = sock.toUtf8();
        std::memcpy(addr.sun_path, s.constData(), static_cast<size_t>(s.size()));
        if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
                      static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + s.size() + 1u)) != 0) {
            ::close(fd);
            return 0;
        }
        QByteArray burst;
        for (int i = 0; i < 220; ++i) {
            QJsonObject req{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), 1000 + i},
                            {QStringLiteral("method"), QStringLiteral("capabilities")},
                            {QStringLiteral("params"), QJsonObject{{QStringLiteral("_auth"), QJsonObject{{QStringLiteral("token"), tok}}}}}};
            burst.append(QJsonDocument(req).toJson(QJsonDocument::Compact)).append('\n');
        }
        qsizetype off = 0;
        while (off < burst.size()) {
            const ssize_t n = ::send(fd, burst.constData() + off, static_cast<size_t>(burst.size() - off), MSG_NOSIGNAL);
            if (n <= 0) break;
            off += static_cast<qsizetype>(n);
        }
        struct timeval tv{5, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::shutdown(fd, SHUT_WR);
        QByteArray resp;
        char buf[8192];
        while (true) {
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            resp.append(buf, static_cast<qsizetype>(n));
        }
        ::close(fd);
        return static_cast<int>(resp.count('\n'));
    });
    while (pipeFut.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    QCOMPARE(pipeFut.get(), 220);
}

void AgentTakeoverTests::testTakeoverApprovalUsesLiveMasksForMaskStack() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-ag-live-mask-XXXXXX"));
    QVERIFY(tmp.isValid());
    rawlab::DarkroomState withMask;
    withMask.params.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonDocument::fromJson(R"({"layers":[{"id":"subject",
        "components":[{"id":"person","kind":"raster","op":"add","enabled":true,"inverted":false,"opacity":100,
        "raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA","source":"test/0"}}],
        "adjustments":{"exposure_ev":0.5}}]})").object());
    rawlab::EditStoreBridge store;
    store.setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data")));
    QVERIFY(store.savePhotoEdit(fixtureDngPath(), withMask, false));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(store.dataDir());
    ctrl.openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u, 8000);
    QVERIFY(ctrl.agent()->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc")), QStringLiteral("win-live-mask")));

    // 审批弹窗出现后、用户点击允许前，用户删除了原来的图像蒙版；审批通过时以最新蒙版为准合并单份 mask_stack。
    const QJsonArray radialB = QJsonDocument::fromJson(R"([{"id":"sky","components":[{"id":"s","kind":"radial_gradient"}]}])").array();
    QJsonObject params{
        {QStringLiteral("session_id"), QStringLiteral("sess-live-mask")},
        {QStringLiteral("changes"), QJsonObject{}},
        {QStringLiteral("mask_stack"), radialB},
        {QStringLiteral("provenance"), QJsonObject{
            {QStringLiteral("source_kind"), QStringLiteral("agent_mcp")},
            {QStringLiteral("source_note"), QStringLiteral("live mask approval test")}
        }}
    };
    bool mutatedDuringApproval = false;
    QObject::connect(ctrl.agent(), &rawlab::AgentController::stateChanged, &ctrl, [&] {
        if (ctrl.agent()->confirmationPending() && !mutatedDuringApproval) {
            mutatedDuringApproval = true;
            ctrl.localTools()->removeLayer(0);
            ctrl.agent()->allowPendingTakeover();
        }
    });

    const QJsonObject reply = callRpcPumpingEvents(
        ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("apply_edits"), params, 77);
    QVERIFY2(mutatedDuringApproval, "Takeover confirmation must run before mask merge uses live masks");
    QVERIFY2(reply.value(QStringLiteral("result")).toObject().value(QStringLiteral("applied")).toBool(),
             QJsonDocument(reply).toJson().left(300).constData());
    QCOMPARE(ctrl.localTools()->layerCount(), 1);
    QCOMPARE(ctrl.darkroomState().params.localMasks.layers.front().id, std::string("sky"));
}

// 用户在步骤列表、接管横条和状态栏里得知“蒙版没有改”：六种语言都要是译文，步骤列表里整句都看得到。
void AgentTakeoverTests::testStepListShowsTheWholeOutcomeInEveryLanguage() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-ag-steps-XXXXXX"));
    QVERIFY(tmp.isValid());
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
    QVERIFY(!engine.rootObjects().isEmpty());
    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    auto* ctrl = win == nullptr ? nullptr : win->property("controller").value<rawlab::DevelopController*>();
    QVERIFY(ctrl != nullptr);
    ctrl->setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data")));
    ctrl->openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() > 0u, 8000);
    auto* agent = ctrl->agent();
    QVERIFY(agent->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc")), QStringLiteral("win-steps")));
    QObject::connect(agent, &rawlab::AgentController::stateChanged, ctrl, [agent] {
        if (agent->confirmationPending()) agent->allowPendingTakeover();
    });
    auto* popup = win->property("agentSettingsPopup").value<QObject*>();
    QVERIFY(popup != nullptr && QMetaObject::invokeMethod(popup, "open"));
    QTRY_VERIFY(popup->property("opened").toBool());

    struct Outcome { const char* edit; const char* reason; const char* text; QStringList alsoChanged = {}; };
    const Outcome outcomes[] = {
        {R"([{"id":"nobody","remove":true}])", "ok", "未变化"},
        {R"([{"kind":"raster","raster":{"width":8,"height":8,"encoding":"zlib-r8"}}])", "raster_mismatch", "找不到对应的图像蒙版，已保留当前照片中的蒙版。"},
        {R"([{"kind":"subject"}])", "unknown_kind", "AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。"},
        // 原因排在字段名后面，字段再多也不能把它截掉。
        {R"([{"kind":"subject"}])", "unknown_kind", "AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。",
         {QStringLiteral("color.grading.balance"), QStringLiteral("color.hsl.hue.aqua"), QStringLiteral("color.hsl.hue.blue"),
          QStringLiteral("color.hsl.saturation.orange"), QStringLiteral("effects.clarity"), QStringLiteral("effects.vignette.amount"),
          QStringLiteral("light.contrast"), QStringLiteral("light.highlights"), QStringLiteral("light.shadows")}},
    };
    const QLocale before;
    const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(before); });
    int requestId = 1;
    for (const QLocale::Language language : {QLocale::Chinese, QLocale::English, QLocale::German, QLocale::French, QLocale::Japanese, QLocale::Spanish}) {
        QLocale::setDefault(QLocale(language));
        for (const Outcome& outcome : outcomes) {
            agent->clearStepLog();
            QJsonObject changes;
            for (const QString& field : outcome.alsoChanged) changes.insert(field, 1.0);
            const QJsonObject reply = callRpcPumpingEvents(agent->endpointPath(), agent->bearerToken(), QStringLiteral("apply_edits"), QJsonObject{
                {QStringLiteral("session_id"), QStringLiteral("steps")},
                {QStringLiteral("changes"), changes},
                {QStringLiteral("mask_stack"), QJsonDocument::fromJson(outcome.edit).array()},
                {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_mcp")}, {QStringLiteral("source_note"), QStringLiteral("steps")}}},
            }, requestId++).value(QStringLiteral("result")).toObject();
            QCOMPARE(reply.value(QStringLiteral("mask_edit"))[QStringLiteral("reason")].toString(), QString::fromUtf8(outcome.reason));

            const QString expected = ctrl->trKey(QString::fromUtf8(outcome.text));
            QVERIFY2(language == QLocale::Chinese || language == QLocale::Japanese || !hasCjkChars(expected), qPrintable(expected));
            const auto detail = [&] { return findVisibleItem(win->contentItem(), QStringLiteral("agentStepDetail")); };
            const QString fields = outcome.alsoChanged.isEmpty() ? QString() : outcome.alsoChanged.join(QStringLiteral(", ")) + QStringLiteral(" · ");
            QTRY_COMPARE(detail() == nullptr ? QString() : detail()->property("text").toString(), fields + expected);
            QTRY_VERIFY2(detail() != nullptr && detail()->width() > 0.0 && !detail()->property("truncated").toBool(), qPrintable(expected));
            const auto shownIn = [&](const char* name) {
                const QQuickItem* item = findVisibleItem(win->contentItem(), QString::fromLatin1(name));
                return item == nullptr ? QString() : item->property("text").toString();
            };
            const bool refused = qstrcmp(outcome.reason, "ok") != 0;
            QTRY_COMPARE(shownIn("persistenceStatusLabel"), expected);
            QTRY_COMPARE(shownIn("agentTakeoverBannerDetail"), refused ? expected : QStringLiteral("steps"));
        }
    }
}

// 用户按着鼠标画到一半，询问窗口弹出来：这一笔要留下，自成一步撤销；接管期间画布上不能再画。
void AgentTakeoverTests::testMouseStrokeIsKeptWhenThePromptOpens() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-ag-stroke-XXXXXX"));
    QVERIFY(tmp.isValid());
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
    QVERIFY(!engine.rootObjects().isEmpty());
    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    auto* ctrl = win == nullptr ? nullptr : win->property("controller").value<rawlab::DevelopController*>();
    QVERIFY(ctrl != nullptr);
    ctrl->setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data")));
    ctrl->openFile(fixtureDngPath());
    QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() > 0u, 8000);
    auto* agent = ctrl->agent();
    QVERIFY(agent->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc")), QStringLiteral("win-stroke")));
    auto* tools = ctrl->localTools();
    QCOMPARE(tools->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::Brush)), 0);
    const auto strokes = [&] { return ctrl->darkroomState().params.localMasks.layers.at(0).components.at(0).brush.strokes; };
    auto* canvas = win->findChild<QQuickItem*>(QStringLiteral("localToolsOverlayItem"));
    QVERIFY(canvas != nullptr);
    const QPoint middle = canvas->mapToScene(QPointF(canvas->width() / 2.0, canvas->height() / 2.0)).toPoint();
    const int undoBefore = ctrl->undoCount();
    QTest::mousePress(win, Qt::LeftButton, {}, middle);
    QTest::mouseMove(win, middle + QPoint(20, 10));
    QTest::mouseMove(win, middle + QPoint(40, 20));
    QCOMPARE(strokes().size(), size_t{1});

    const QJsonObject params{
        {QStringLiteral("session_id"), QStringLiteral("stroke")},
        {QStringLiteral("changes"), QJsonObject{{QStringLiteral("light.contrast"), 10.0}}},
        {QStringLiteral("mask_stack"), QJsonDocument::fromJson(R"([{"id":"sky","kind":"linear_gradient"}])").array()},
        {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_mcp")}, {QStringLiteral("source_note"), QStringLiteral("stroke")}}},
    };
    auto pending = std::async(std::launch::async, [=, socket = agent->endpointPath(), token = agent->bearerToken()] {
        return sendUdsRpc(socket, token, QStringLiteral("apply_edits"), params, 1);
    });
    auto* dialog = win->findChild<QObject*>(QStringLiteral("agentTakeoverConfirmDialog"));
    QVERIFY(dialog != nullptr);
    QTRY_VERIFY(dialog->property("opened").toBool());
    QVERIFY(agent->confirmationPending());
    agent->allowPendingTakeover();
    while (pending.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    const QJsonObject reply = pending.get();
    QCOMPARE(reply.value(QStringLiteral("result"))[QStringLiteral("mask_edit")][QStringLiteral("added")].toInt(), 1);
    QCOMPARE(strokes().size(), size_t{1});
    QVERIFY(strokes().at(0).points.size() >= 2u);
    QCOMPARE(ctrl->undoCount(), undoBefore + 2);

    QTest::mouseMove(win, middle + QPoint(60, 30));
    QTest::mouseRelease(win, Qt::LeftButton, {}, middle + QPoint(60, 30));
    QTRY_VERIFY(!dialog->property("visible").toBool());
    QTest::mousePress(win, Qt::LeftButton, {}, middle - QPoint(30, 0));
    QTest::mouseMove(win, middle - QPoint(60, 0));
    QTest::mouseRelease(win, Qt::LeftButton, {}, middle - QPoint(60, 0));
    QCOMPARE(strokes().size(), size_t{1});
    QCOMPARE(ctrl->undoCount(), undoBefore + 2);

    agent->stopActiveTakeover();
    ctrl->undo();
    QCOMPARE(ctrl->localTools()->layerCount(), 1);
    QCOMPARE(strokes().size(), size_t{1});
    ctrl->undo();
    QVERIFY(strokes().empty());
}

// 正在导出时拒绝 AI 助手的修改：Agent 仍收到 busy，但状态栏要让用户看到“AI 助手的修改没有应用。”。
void AgentTakeoverTests::testExportBusyRefusalShowsNoticeInStatusBar() {
    const QLocale savedLocale;
    const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(savedLocale); });
    QLocale::setDefault(QLocale(QLocale::German, QLocale::Germany));

    QTemporaryDir tmp(QStringLiteral("/tmp/rl-ag-expbusy-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString bigPng = QDir(tmp.path()).filePath(QStringLiteral("big.png"));
    {
        QImage img(2400, 1800, QImage::Format_RGBA8888);
        img.fill(QColor(80, 120, 160));
        QVERIFY(img.save(bigPng));
    }

    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
    QVERIFY(!engine.rootObjects().isEmpty());
    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    auto* ctrl = win == nullptr ? nullptr : win->property("controller").value<rawlab::DevelopController*>();
    QVERIFY(ctrl != nullptr);
    win->show();
    QVERIFY(QTest::qWaitForWindowExposed(win));

    ctrl->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl->setPreviewLongEdge(256);
    ctrl->setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data")));
    ctrl->openFile(bigPng);
    QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() > 0u && !ctrl->busy(), 10000);

    auto* agent = ctrl->agent();
    QVERIFY(agent->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc")), QStringLiteral("win-expbusy")));

    const auto shownIn = [&](const char* name) {
        const QQuickItem* item = findVisibleItem(win->contentItem(), QString::fromLatin1(name));
        return item == nullptr ? QString() : item->property("text").toString();
    };
    const QString expectedExporting = ctrl->trKey(QStringLiteral("正在导出…"));
    const QString expectedRefused = ctrl->trKey(QStringLiteral("AI 助手的修改没有应用。"));
    QVERIFY(expectedRefused != QStringLiteral("AI 助手的修改没有应用。"));

    for (int i = 0; i < 3; ++i) {
        ctrl->startExport(QDir(tmp.path()).filePath(QStringLiteral("out-%1.tif").arg(i)),
                          1, 0, 92, 0, 0, 0, false, false);
    }
    QVERIFY(ctrl->exporting());
    QTRY_COMPARE(shownIn("persistenceStatusLabel"), expectedExporting);

    const QJsonObject params{
        {QStringLiteral("session_id"), QStringLiteral("exp-busy")},
        {QStringLiteral("changes"), QJsonObject{{QStringLiteral("light.exposure"), 0.5}}},
        {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_mcp")},
                                                   {QStringLiteral("source_note"), QStringLiteral("Export busy")}}},
    };
    const QJsonObject reply = callRpcPumpingEvents(
        agent->endpointPath(), agent->bearerToken(), QStringLiteral("apply_edits"), params, 1);
    QCOMPARE(reply.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32015);
    QCOMPARE(reply.value(QStringLiteral("error")).toObject().value(QStringLiteral("data")).toObject().value(QStringLiteral("reason")).toString(),
             QStringLiteral("busy"));
    QVERIFY(ctrl->exporting());
    QCOMPARE(shownIn("persistenceStatusLabel"), expectedRefused);

    // 提示 8 秒后让位，导出结果不能一直被它盖住。
    QTRY_VERIFY_WITH_TIMEOUT(!ctrl->exporting(), 20000);
    QTRY_VERIFY_WITH_TIMEOUT(shownIn("persistenceStatusLabel").startsWith(ctrl->trKey(QStringLiteral("导出完成"))), 12000);

    ctrl->setExposureEv(0.2, false);
    QVERIFY(ctrl->flushPendingSave());
    QTRY_COMPARE(shownIn("persistenceStatusLabel"), ctrl->trKey(QStringLiteral("已保存")));
}

void AgentTakeoverTests::testRasterWhiteBalanceModesAndMasterRecipeLock() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-ag-rwb-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString greyPng = QDir(tmp.path()).filePath(QStringLiteral("grey.png"));
    {
        QImage img(160, 120, QImage::Format_RGBA8888);
        img.fill(QColor(128, 128, 128));
        QVERIFY(img.save(greyPng));
    }

    rawlab::DevelopController ctrl;
    ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl.setPreviewLongEdge(160);
    ctrl.setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data")));
    ctrl.openFile(greyPng);
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u && !ctrl.busy(), 10000);
    QVERIFY(ctrl.agent()->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc")), QStringLiteral("win-rwb")));
    QObject::connect(ctrl.agent(), &rawlab::AgentController::stateChanged, &ctrl, [&ctrl] {
        if (ctrl.agent()->confirmationPending()) ctrl.agent()->allowPendingTakeover();
    });

    int id = 1;
    auto apply = [&](const QJsonObject& changes, const QString& mode = QStringLiteral("diff")) {
        return callRpcPumpingEvents(
            ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("apply_edits"),
            QJsonObject{
                {QStringLiteral("session_id"), QStringLiteral("sess-rwb")},
                {QStringLiteral("mode"), mode},
                {QStringLiteral("units"), QStringLiteral("ui")},
                {QStringLiteral("changes"), changes},
                {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_cli")},
                                                           {QStringLiteral("source_note"), QStringLiteral("Raster WB")}}},
            }, id++).value(QStringLiteral("result")).toObject();
    };

    // 设为 4000/+18 后，mode=temperature/relative 保留数值，mode=camera/none 重置为 6500/0。
    QVERIFY(apply(QJsonObject{{QStringLiteral("color.white_balance.temperature_kelvin"), -2500.0},
                              {QStringLiteral("color.white_balance.tint"), 18.0}}).value(QStringLiteral("applied")).toBool());
    QVERIFY(std::abs(ctrl.wbTempKelvin() - 4000.0) < 1.0 && std::abs(ctrl.wbTint() - 18.0) < 0.1);
    for (const char* keep : {"temperature", "relative"}) {
        QVERIFY(apply(QJsonObject{{QStringLiteral("color.white_balance.mode"), QString::fromLatin1(keep)}}).value(QStringLiteral("applied")).toBool());
        QVERIFY(std::abs(ctrl.wbTempKelvin() - 4000.0) < 1.0 && std::abs(ctrl.wbTint() - 18.0) < 0.1);
    }
    for (const char* reset : {"camera", "none"}) {
        QVERIFY(apply(QJsonObject{{QStringLiteral("color.white_balance.temperature_kelvin"), 4000.0},
                                  {QStringLiteral("color.white_balance.tint"), 18.0}}, QStringLiteral("absolute")).value(QStringLiteral("applied")).toBool());
        QVERIFY(apply(QJsonObject{{QStringLiteral("color.white_balance.mode"), QString::fromLatin1(reset)}}).value(QStringLiteral("applied")).toBool());
        QVERIFY2(std::abs(ctrl.wbTempKelvin() - 6500.0) < 1.0 && std::abs(ctrl.wbTint()) < 0.1,
                 qPrintable(QStringLiteral("mode=%1 got %2/%3").arg(QString::fromLatin1(reset)).arg(ctrl.wbTempKelvin()).arg(ctrl.wbTint())));
    }

    // v6 大师配方放开普通照片相对白平衡：允许色温/色调写入，不再被拦进 clamped_fields。
    ctrl.agent()->stopActiveTakeover();
    ctrl.applyMasterRecipe(QStringLiteral("hamada_daylight_v2"));
    QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 8000);
    const QJsonObject unlocked = callRpcPumpingEvents(
        ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("apply_edits"),
        QJsonObject{
            {QStringLiteral("session_id"), QStringLiteral("sess-rwb-2")},
            {QStringLiteral("mode"), QStringLiteral("diff")},
            {QStringLiteral("units"), QStringLiteral("ui")},
            {QStringLiteral("changes"), QJsonObject{{QStringLiteral("color.white_balance.temperature_kelvin"), -2500.0},
                                                    {QStringLiteral("light.exposure"), 0.2}}},
            {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_cli")},
                                                       {QStringLiteral("source_note"), QStringLiteral("Recipe v6 raster WB")}}},
        }, id++).value(QStringLiteral("result")).toObject();
    QVERIFY(unlocked.value(QStringLiteral("applied")).toBool());
    const QJsonArray appliedFields = unlocked.value(QStringLiteral("applied_fields")).toArray();
    const QJsonArray clampedFields = unlocked.value(QStringLiteral("clamped_fields")).toArray();
    QVERIFY(appliedFields.contains(QStringLiteral("light.exposure")));
    QVERIFY(appliedFields.contains(QStringLiteral("color.white_balance.temperature_kelvin")));
    QVERIFY(!clampedFields.contains(QStringLiteral("color.white_balance.temperature_kelvin")));
    QVERIFY(std::abs(ctrl.wbTempKelvin() - 4000.0) < 1.0);
    const QJsonObject stateReply = unlocked.value(QStringLiteral("state")).toObject();
    QVERIFY(stateReply.value(QStringLiteral("recipe_overlay")).isObject());
    QCOMPARE(stateReply.value(QStringLiteral("recipe_overlay")).toObject().value(QStringLiteral("id")).toString(),
             QStringLiteral("hamada_daylight_v2"));
}

void AgentTakeoverTests::testDiffKelvinTargetDisambiguationOnRasterAndRaw() {
    QTemporaryDir tmp(QStringLiteral("/tmp/rl-ag-kelvin-XXXXXX"));
    QVERIFY(tmp.isValid());
    const QString greyPng = QDir(tmp.path()).filePath(QStringLiteral("grey.png"));
    {
        QImage img(120, 90, QImage::Format_RGBA8888);
        img.fill(QColor(128, 128, 128));
        QVERIFY(img.save(greyPng));
    }

    rawlab::DevelopController ctrl;
    ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl.setPreviewLongEdge(120);
    ctrl.setDataDir(QDir(tmp.path()).filePath(QStringLiteral("data")));
    QVERIFY(ctrl.agent()->startIpcServer(QDir(tmp.path()).filePath(QStringLiteral("ipc")), QStringLiteral("win-kelvin")));
    QObject::connect(ctrl.agent(), &rawlab::AgentController::stateChanged, &ctrl, [&ctrl] {
        if (ctrl.agent()->confirmationPending()) ctrl.agent()->allowPendingTakeover();
    });

    int id = 1;
    for (const QString& photo : {greyPng, fixtureDngPath()}) {
        ctrl.openFile(photo);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() > 0u && !ctrl.busy(), 10000);
        (void)callRpcPumpingEvents(ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(),
                                   QStringLiteral("get_state"), QJsonObject{}, id++);
        const QString sid = QStringLiteral("sess-k-%1").arg(id);
        auto applyTemp = [&](double val, const QString& mode) {
            return callRpcPumpingEvents(
                ctrl.agent()->endpointPath(), ctrl.agent()->bearerToken(), QStringLiteral("apply_edits"),
                QJsonObject{
                    {QStringLiteral("session_id"), sid},
                    {QStringLiteral("mode"), mode},
                    {QStringLiteral("units"), QStringLiteral("ui")},
                    {QStringLiteral("changes"), QJsonObject{{QStringLiteral("color.white_balance.temperature_kelvin"), val}}},
                    {QStringLiteral("provenance"), QJsonObject{{QStringLiteral("source_kind"), QStringLiteral("agent_cli")},
                                                               {QStringLiteral("source_note"), QStringLiteral("Kelvin")}}},
                }, id++).value(QStringLiteral("result")).toObject();
        };

        QVERIFY(applyTemp(4000.0, QStringLiteral("absolute")).value(QStringLiteral("applied")).toBool());
        QVERIFY(std::abs(ctrl.wbTempKelvin() - 4000.0) < 1.0);

        // diff 模式传入 [2000, 50000] 的精确开尔文值 5000，应视为目标 5000 K 而非 4000+5000=9000 K。
        QVERIFY(applyTemp(5000.0, QStringLiteral("diff")).value(QStringLiteral("applied")).toBool());
        QVERIFY2(std::abs(ctrl.wbTempKelvin() - 5000.0) < 1.0,
                 qPrintable(QStringLiteral("%1: diff 5000 from 4000 got %2").arg(photo).arg(ctrl.wbTempKelvin())));

        // 相对差值 +300 与 -300 仍按加减生效。
        QVERIFY(applyTemp(300.0, QStringLiteral("diff")).value(QStringLiteral("applied")).toBool());
        QVERIFY2(std::abs(ctrl.wbTempKelvin() - 5300.0) < 1.0,
                 qPrintable(QStringLiteral("%1: diff +300 from 5000 got %2").arg(photo).arg(ctrl.wbTempKelvin())));
        QVERIFY(applyTemp(-300.0, QStringLiteral("diff")).value(QStringLiteral("applied")).toBool());
        QVERIFY2(std::abs(ctrl.wbTempKelvin() - 5000.0) < 1.0,
                 qPrintable(QStringLiteral("%1: diff -300 from 5300 got %2").arg(photo).arg(ctrl.wbTempKelvin())));

        ctrl.agent()->stopActiveTakeover();
    }
}

QTEST_MAIN(AgentTakeoverTests)
#include "agent_takeover_tests.moc"
