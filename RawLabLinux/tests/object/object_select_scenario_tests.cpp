#include "Bridge/ObjectMask/ObjectSelectState.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QTest>

using rawlab::LocalMaskLayerState;
using rawlab::LocalMaskStackState;
using rawlab::MaskComponentKind;
using rawlab::MaskComponentState;
using rawlab::ObjectMaskFailure;
using rawlab::ObjectMaskPhoto;
using rawlab::ObjectPrompt;
using rawlab::ObjectSelection;
using rawlab::ObjectSelectState;
using rawlab::RasterMaskParams;

namespace {

const QMap<QString, ObjectMaskPhoto>& photos() {
    static const QMap<QString, ObjectMaskPhoto> map{
        {QStringLiteral("a"), ObjectMaskPhoto{QStringLiteral("a.arw"), 1u, QStringLiteral(";lens=off"), 0u}},
        {QStringLiteral("aLens"), ObjectMaskPhoto{QStringLiteral("a.arw"), 1u, QStringLiteral(";lens=11111111"), 0u}},
        {QStringLiteral("aX3f"), ObjectMaskPhoto{QStringLiteral("a.arw"), 1u, QStringLiteral(";lens=off"), 1u}},
        {QStringLiteral("b"), ObjectMaskPhoto{QStringLiteral("b.arw"), 2u, QStringLiteral(";lens=off"), 0u}},
    };
    return map;
}

QString photoKey(const ObjectMaskPhoto& photo) {
    for (auto it = photos().cbegin(); it != photos().cend(); ++it) {
        if (it.value() == photo) return it.key();
    }
    return QStringLiteral("?");
}

std::optional<ObjectMaskFailure> parseFailure(const QString& raw) {
    if (raw == QStringLiteral("modelMissing")) return ObjectMaskFailure::ModelMissing;
    if (raw == QStringLiteral("unsupported")) return ObjectMaskFailure::Unsupported;
    if (raw == QStringLiteral("deviceMissing")) return ObjectMaskFailure::DeviceMissing;
    if (raw == QStringLiteral("outOfMemory")) return ObjectMaskFailure::OutOfMemory;
    if (raw == QStringLiteral("maskTooLarge")) return ObjectMaskFailure::MaskTooLarge;
    if (raw == QStringLiteral("cancelled")) return ObjectMaskFailure::Cancelled;
    if (raw == QStringLiteral("failed")) return ObjectMaskFailure::Failed;
    return std::nullopt;
}

QString hintName(const std::optional<ObjectSelectState::Hint>& hint) {
    if (!hint) return {};
    switch (hint->kind) {
        case ObjectSelectState::HintKind::ModelMissing: return QStringLiteral("modelMissing");
        case ObjectSelectState::HintKind::Preparing: return QStringLiteral("preparing");
        case ObjectSelectState::HintKind::Draw: return QStringLiteral("draw");
        case ObjectSelectState::HintKind::Finding: return QStringLiteral("finding");
        case ObjectSelectState::HintKind::Correct: return QStringLiteral("correct");
        case ObjectSelectState::HintKind::StillWrong: return QStringLiteral("stillWrong");
        case ObjectSelectState::HintKind::Refining: return QStringLiteral("refining");
        case ObjectSelectState::HintKind::Notice: break;
    }
    if (!hint->notice) return {};
    switch (*hint->notice) {
        case ObjectSelectState::Notice::NothingFound: return QStringLiteral("nothingFound");
        case ObjectSelectState::Notice::EdgesNotRefined: return QStringLiteral("edgesNotRefined");
        case ObjectSelectState::Notice::PhotoChanged: return QStringLiteral("photoChanged");
        case ObjectSelectState::Notice::TooManyPoints: return QStringLiteral("tooManyPoints");
        case ObjectSelectState::Notice::Failed: return QStringLiteral("failed");
        case ObjectSelectState::Notice::Unsupported: return QStringLiteral("unsupported");
        case ObjectSelectState::Notice::DeviceMissing: return QStringLiteral("deviceMissing");
        case ObjectSelectState::Notice::MaskTooLarge: return QStringLiteral("maskTooLarge");
        case ObjectSelectState::Notice::OutOfMemory: return QStringLiteral("outOfMemory");
        case ObjectSelectState::Notice::StackFull: return QStringLiteral("stackFull");
    }
    return {};
}

QJsonObject fixtureRoot() {
    QString path = QStringLiteral(RAWLAB_SOURCE_ROOT "/Shared/fixtures/object-select-v1.json");
    if (!QFile::exists(path)) {
        const QString overridePath = qEnvironmentVariable("RAWLAB_OBJECT_SELECT_FIXTURE");
        if (!overridePath.isEmpty()) path = overridePath;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

struct Look {
    QStringList effects;
    QString tool;
    QString hint;
    QString slowHint;
    QStringList can;
    std::optional<std::array<double, 4>> box;
    std::vector<std::array<double, 3>> points;
    QString mask;
    std::optional<bool> answer;

    bool operator==(const Look& o) const {
        return effects == o.effects && tool == o.tool && hint == o.hint && slowHint == o.slowHint &&
               can == o.can && box == o.box && points == o.points && mask == o.mask && answer == o.answer;
    }
};

Look expectedLook(const QJsonObject& step) {
    Look out;
    for (const QJsonValue& v : step.value(QStringLiteral("effects")).toArray()) out.effects.append(v.toString());
    out.tool = step.value(QStringLiteral("tool")).toString();
    out.hint = step.value(QStringLiteral("hint")).toString();
    out.slowHint = step.value(QStringLiteral("slowHint")).toString();
    for (const QJsonValue& v : step.value(QStringLiteral("can")).toArray()) out.can.append(v.toString());
    if (step.contains(QStringLiteral("box"))) {
        const QJsonArray arr = step.value(QStringLiteral("box")).toArray();
        out.box = std::array<double, 4>{arr.at(0).toDouble(), arr.at(1).toDouble(), arr.at(2).toDouble(), arr.at(3).toDouble()};
    }
    for (const QJsonValue& v : step.value(QStringLiteral("points")).toArray()) {
        const QJsonArray p = v.toArray();
        out.points.push_back({p.at(0).toDouble(), p.at(1).toDouble(), p.at(2).toDouble()});
    }
    out.mask = step.value(QStringLiteral("mask")).toString();
    if (step.contains(QStringLiteral("answer"))) out.answer = step.value(QStringLiteral("answer")).toBool();
    return out;
}

Look actualLook(const ObjectSelectState& state, const QStringList& effects, std::optional<bool> answer) {
    Look out;
    out.effects = effects;
    out.tool = state.isFinishing() ? QStringLiteral("finishing")
                                   : (state.isOpen() ? QStringLiteral("open") : QStringLiteral("closed"));
    out.hint = hintName(state.hint(false));
    const QString slow = hintName(state.hint(true));
    if (slow != out.hint) out.slowHint = slow;
    if (state.canStepBack()) out.can.append(QStringLiteral("stepBack"));
    if (state.canFinish()) out.can.append(QStringLiteral("finish"));
    const ObjectPrompt p = state.prompt();
    if (p.box) out.box = std::array<double, 4>{p.box->left(), p.box->top(), p.box->right(), p.box->bottom()};
    for (const auto& pt : p.points) out.points.push_back({pt.x, pt.y, pt.add ? 1.0 : 0.0});
    if (const auto sel = state.selection(); sel && sel->raster) {
        out.mask = sel->raster->json.value(QStringLiteral("source")).toString();
    }
    out.answer = answer;
    return out;
}

QString formatLook(const Look& l) {
    QStringList pts;
    for (const auto& p : l.points) pts.append(QStringLiteral("[%1,%2,%3]").arg(p[0]).arg(p[1]).arg(p[2]));
    const QString boxStr = l.box ? QStringLiteral("[%1,%2,%3,%4]").arg((*l.box)[0]).arg((*l.box)[1]).arg((*l.box)[2]).arg((*l.box)[3])
                                 : QStringLiteral("none");
    return QStringLiteral("tool=%1 hint=%2 slowHint=%3 can=[%4] effects=[%5] box=%6 points=[%7] mask=%8 answer=%9")
        .arg(l.tool, l.hint, l.slowHint, l.can.join(QLatin1Char(',')), l.effects.join(QLatin1Char(',')),
             boxStr, pts.join(QLatin1Char(',')), l.mask,
             l.answer ? (*l.answer ? QStringLiteral("true") : QStringLiteral("false")) : QStringLiteral("none"));
}

ObjectSelectState::SelectionResult parseSelectionResult(const QString& raw, bool& ok) {
    ok = true;
    if (raw == QStringLiteral("nothing")) return std::optional<ObjectSelection>{};
    if (const auto failure = parseFailure(raw)) return *failure;
    if (raw == QStringLiteral("ready")) {
        ok = false;
        return ObjectMaskFailure::Failed;
    }
    const auto raster = RasterMaskParams::fromJson(QJsonObject{
        {QStringLiteral("width"), 2},
        {QStringLiteral("height"), 1},
        {QStringLiteral("encoding"), QStringLiteral("zlib-r8")},
        {QStringLiteral("data"), QStringLiteral("eA==")},
        {QStringLiteral("source"), raw}
    });
    if (!raster || !raster->isValid()) {
        ok = false;
        return ObjectMaskFailure::Failed;
    }
    QByteArray coverage;
    coverage.append(static_cast<char>(255));
    coverage.append(static_cast<char>(0));
    return std::optional<ObjectSelection>{ObjectSelection{raster, coverage, raw.startsWith(QStringLiteral("fine"))}};
}

std::shared_ptr<const RasterMaskParams> makeRaster(int width, int height, const QString& source, int dataChars = 4) {
    const int padded = std::max(4, ((dataChars + 3) / 4) * 4);
    return RasterMaskParams::fromJson(QJsonObject{
        {QStringLiteral("width"), width},
        {QStringLiteral("height"), height},
        {QStringLiteral("encoding"), QStringLiteral("zlib-r8")},
        {QStringLiteral("data"), QString(padded, QLatin1Char('A'))},
        {QStringLiteral("source"), source}
    });
}

LocalMaskLayerState makeRasterLayer(const std::shared_ptr<const RasterMaskParams>& raster) {
    MaskComponentState comp{};
    comp.id = "c1";
    comp.kind = MaskComponentKind::Raster;
    comp.raster = raster;
    LocalMaskLayerState layer{};
    layer.id = "l1";
    layer.components.push_back(std::move(comp));
    return layer;
}

}  // namespace

class ObjectSelectScenarioTests : public QObject {
    Q_OBJECT

private:
    void replayScenario(const QJsonObject& scenario, QSet<QString>& seenEvents) {
        const QString id = scenario.value(QStringLiteral("id")).toString();
        const QJsonArray steps = scenario.value(QStringLiteral("steps")).toArray();
        ObjectSelectState state;
        QMap<QString, ObjectSelectState::Ticket> tickets;

        for (qsizetype idx = 0; idx < steps.size(); ++idx) {
            const QJsonObject step = steps.at(idx).toObject();
            const QString event = step.value(QStringLiteral("event")).toString();
            const QString label = QStringLiteral("%1, step %2").arg(id).arg(idx + 1);
            seenEvents.insert(event);
            const int times = step.value(QStringLiteral("times")).toInt(1);
            QVERIFY2(times >= 1, qPrintable(label));

            QStringList lastEffects;
            std::optional<bool> answer;
            for (int iter = 0; iter < times; ++iter) {
                std::vector<ObjectSelectState::Effect> rawEffects;
                std::optional<bool> mayWriteAnswer;

                const auto getPhoto = [&]() -> std::optional<ObjectMaskPhoto> {
                    const QString key = step.value(QStringLiteral("photo")).toString();
                    return photos().contains(key) ? std::optional<ObjectMaskPhoto>(photos().value(key)) : std::nullopt;
                };
                const auto getTicket = [&]() -> std::optional<ObjectSelectState::Ticket> {
                    const QString key = step.value(QStringLiteral("ticket")).toString();
                    return tickets.contains(key) ? std::optional<ObjectSelectState::Ticket>(tickets.value(key)) : std::nullopt;
                };

                if (event == QStringLiteral("open")) {
                    const auto p = getPhoto();
                    QVERIFY2(p.has_value(), qPrintable(label));
                    rawEffects = state.open(*p, step.value(QStringLiteral("hasRoom")).toBool(true));
                } else if (event == QStringLiteral("draw")) {
                    const QJsonArray d = step.value(QStringLiteral("drag")).toArray();
                    QCOMPARE(d.size(), 4);
                    rawEffects = state.draw(QRectF(d.at(0).toDouble(), d.at(1).toDouble(),
                                                   d.at(2).toDouble() - d.at(0).toDouble(),
                                                   d.at(3).toDouble() - d.at(1).toDouble()));
                } else if (event == QStringLiteral("click")) {
                    const QJsonArray at = step.value(QStringLiteral("at")).toArray();
                    QCOMPARE(at.size(), 2);
                    std::optional<size_t> hit;
                    if (step.contains(QStringLiteral("hit")) && !step.value(QStringLiteral("hit")).isNull()) {
                        const int h = step.value(QStringLiteral("hit")).toInt(-1);
                        if (h >= 0) hit = static_cast<size_t>(h);
                    }
                    rawEffects = state.click(at.at(0).toDouble(), at.at(1).toDouble(), hit);
                } else if (event == QStringLiteral("stepBack")) {
                    rawEffects = state.stepBack();
                } else if (event == QStringLiteral("finish")) {
                    rawEffects = state.finish();
                } else if (event == QStringLiteral("cancel")) {
                    rawEffects = state.cancel();
                } else if (event == QStringLiteral("leave")) {
                    rawEffects = state.leave();
                } else if (event == QStringLiteral("photoChanged")) {
                    const auto p = getPhoto();
                    QVERIFY2(p.has_value(), qPrintable(label));
                    rawEffects = state.photoChanged(*p);
                } else if (event == QStringLiteral("modelInstalled")) {
                    rawEffects = state.modelInstalled();
                } else if (event == QStringLiteral("suspend")) {
                    rawEffects = state.suspend();
                } else if (event == QStringLiteral("resume")) {
                    rawEffects = state.resume();
                } else if (event == QStringLiteral("opened")) {
                    const auto t = getTicket();
                    QVERIFY2(t.has_value(), qPrintable(label));
                    const QString res = step.value(QStringLiteral("result")).toString();
                    std::optional<ObjectMaskFailure> failure;
                    if (res != QStringLiteral("ready")) {
                        failure = parseFailure(res);
                        QVERIFY2(failure.has_value(), qPrintable(label));
                    }
                    rawEffects = state.opened(*t, failure);
                } else if (event == QStringLiteral("selected")) {
                    const auto t = getTicket();
                    QVERIFY2(t.has_value(), qPrintable(label));
                    bool ok = false;
                    const auto res = parseSelectionResult(step.value(QStringLiteral("result")).toString(), ok);
                    QVERIFY2(ok, qPrintable(label));
                    rawEffects = state.selected(*t, res);
                } else if (event == QStringLiteral("settled")) {
                    const auto t = getTicket();
                    QVERIFY2(t.has_value(), qPrintable(label));
                    rawEffects = state.settled(*t);
                } else if (event == QStringLiteral("refined")) {
                    const auto t = getTicket();
                    QVERIFY2(t.has_value(), qPrintable(label));
                    bool ok = false;
                    const auto res = parseSelectionResult(step.value(QStringLiteral("result")).toString(), ok);
                    QVERIFY2(ok, qPrintable(label));
                    rawEffects = state.refined(*t, res);
                } else if (event == QStringLiteral("mayWrite")) {
                    const auto t = getTicket();
                    const auto p = getPhoto();
                    QVERIFY2(t.has_value() && p.has_value(), qPrintable(label));
                    mayWriteAnswer = state.mayWrite(*t, *p);
                } else if (event == QStringLiteral("written")) {
                    const auto t = getTicket();
                    QVERIFY2(t.has_value(), qPrintable(label));
                    rawEffects = state.written(*t);
                } else if (event == QStringLiteral("notWritten")) {
                    const auto t = getTicket();
                    QVERIFY2(t.has_value(), qPrintable(label));
                    rawEffects = state.notWritten(*t);
                } else {
                    QFAIL(qPrintable(QStringLiteral("%1: unknown event %2").arg(label, event)));
                }

                QStringList recorded;
                const auto recordTicket = [&](const ObjectSelectState::Ticket& t) {
                    const QString tid = QStringLiteral("%1.%2.%3").arg(photoKey(t.photo)).arg(t.opening).arg(t.ask);
                    tickets.insert(tid, t);
                    return tid;
                };
                for (const auto& ef : rawEffects) {
                    switch (ef.kind) {
                        case ObjectSelectState::EffectKind::Open:
                            recorded.append(QStringLiteral("open ") + recordTicket(ef.ticket));
                            break;
                        case ObjectSelectState::EffectKind::Select:
                            QVERIFY2(ef.prompt == state.prompt(), qPrintable(label + QStringLiteral(": select prompt")));
                            recorded.append(QStringLiteral("select ") + recordTicket(ef.ticket));
                            break;
                        case ObjectSelectState::EffectKind::Settle:
                            recorded.append(QStringLiteral("settle ") + recordTicket(ef.ticket));
                            break;
                        case ObjectSelectState::EffectKind::Refine:
                            QVERIFY2(ef.prompt == state.prompt(), qPrintable(label + QStringLiteral(": refine prompt")));
                            recorded.append(QStringLiteral("refine ") + recordTicket(ef.ticket));
                            break;
                        case ObjectSelectState::EffectKind::Write:
                            recorded.append(QStringLiteral("write %1 %2").arg(
                                recordTicket(ef.ticket),
                                ef.selection.raster ? ef.selection.raster->json.value(QStringLiteral("source")).toString() : QString()));
                            break;
                        case ObjectSelectState::EffectKind::CancelRefine:
                            recorded.append(QStringLiteral("cancelRefine"));
                            break;
                        case ObjectSelectState::EffectKind::Cancel:
                            recorded.append(QStringLiteral("cancel"));
                            break;
                        case ObjectSelectState::EffectKind::Idle:
                            recorded.append(QStringLiteral("idle"));
                            break;
                        case ObjectSelectState::EffectKind::Close:
                            recorded.append(QStringLiteral("close"));
                            break;
                    }
                }
                if (iter > 0) QVERIFY2(recorded == lastEffects, qPrintable(label));
                lastEffects = recorded;
                answer = mayWriteAnswer;
            }

            const Look actual = actualLook(state, lastEffects, answer);
            const Look expected = expectedLook(step);
            QVERIFY2(actual == expected, qPrintable(
                QStringLiteral("%1\n  actual:   %2\n  expected: %3").arg(label, formatLook(actual), formatLook(expected))));
        }
    }

private slots:
    void replaySharedScenarios() {
        const QJsonObject root = fixtureRoot();
        QVERIFY2(!root.isEmpty(), "Failed to load Shared/fixtures/object-select-v1.json");
        QCOMPARE(root.value(QStringLiteral("schemaVersion")).toInt(), 1);

        // 验证 inside（含局部 rect 的点内外判断）
        const QJsonObject inside = root.value(QStringLiteral("inside")).toObject();
        const QJsonArray covArr = inside.value(QStringLiteral("coverage")).toArray();
        QByteArray coverage;
        for (const QJsonValue& v : covArr) coverage.append(static_cast<char>(v.toInt()));
        const auto raster = RasterMaskParams::fromJson(QJsonObject{
            {QStringLiteral("width"), inside.value(QStringLiteral("width")).toInt()},
            {QStringLiteral("height"), inside.value(QStringLiteral("height")).toInt()},
            {QStringLiteral("encoding"), QStringLiteral("zlib-r8")},
            {QStringLiteral("data"), QStringLiteral("eA==")},
            {QStringLiteral("rect"), inside.value(QStringLiteral("rect")).toArray()}
        });
        QVERIFY(raster && raster->isValid());
        const ObjectSelection sel{raster, coverage, true};
        const QJsonArray pts = inside.value(QStringLiteral("points")).toArray();
        QCOMPARE(pts.size(), 6);
        for (const QJsonValue& pv : pts) {
            const QJsonArray p = pv.toArray();
            QCOMPARE(sel.contains(p.at(0).toDouble(), p.at(1).toDouble()), p.at(2).toInt() == 1);
        }

        // 回放全部共享场景
        const QJsonArray scenarios = root.value(QStringLiteral("scenarios")).toArray();
        QVERIFY(scenarios.size() >= 34);
        QSet<QString> seenIds;
        QSet<QString> seenEvents;
        std::optional<QJsonObject> oomScenario;
        for (const QJsonValue& sv : scenarios) {
            const QJsonObject sc = sv.toObject();
            const QString id = sc.value(QStringLiteral("id")).toString();
            QVERIFY2(!seenIds.contains(id), qPrintable(id));
            seenIds.insert(id);
            replayScenario(sc, seenEvents);
            if (id == QStringLiteral("out-of-memory-while-preparing")) oomScenario = sc;
        }
        static const QSet<QString> kAllEvents{
            QStringLiteral("open"), QStringLiteral("draw"), QStringLiteral("click"), QStringLiteral("stepBack"),
            QStringLiteral("finish"), QStringLiteral("cancel"), QStringLiteral("leave"), QStringLiteral("photoChanged"),
            QStringLiteral("modelInstalled"), QStringLiteral("suspend"), QStringLiteral("resume"), QStringLiteral("opened"),
            QStringLiteral("selected"), QStringLiteral("settled"), QStringLiteral("refined"), QStringLiteral("mayWrite"),
            QStringLiteral("written"), QStringLiteral("notWritten")
        };
        QCOMPARE(seenEvents, kAllEvents);

        // C11：用 deviceMissing 替换 outOfMemory 二次回放 out-of-memory-while-preparing
        QVERIFY(oomScenario.has_value());
        QJsonObject deviceScenario = *oomScenario;
        deviceScenario.insert(QStringLiteral("id"), QStringLiteral("device-missing-while-preparing"));
        QJsonArray replacedSteps;
        for (const QJsonValue& sv : deviceScenario.value(QStringLiteral("steps")).toArray()) {
            QJsonObject st = sv.toObject();
            if (st.value(QStringLiteral("result")).toString() == QStringLiteral("outOfMemory")) {
                st.insert(QStringLiteral("result"), QStringLiteral("deviceMissing"));
            }
            if (st.value(QStringLiteral("hint")).toString() == QStringLiteral("outOfMemory")) {
                st.insert(QStringLiteral("hint"), QStringLiteral("deviceMissing"));
            }
            replacedSteps.append(st);
        }
        deviceScenario.insert(QStringLiteral("steps"), replacedSteps);
        QSet<QString> extraEvents;
        replayScenario(deviceScenario, extraEvents);
    }

    void roomAndSelectsOnlyObjects() {
        LocalMaskStackState empty;
        QVERIFY(rawlab::hasRoomForObjectMask(empty));
        QVERIFY(!rawlab::selectsOnlyObjects(empty));
        const auto fullBudget = rawlab::freeRasterBudget(empty);
        QCOMPARE(fullBudget.pixels, uint64_t{rawlab::kLocalMaskMaxStackRasterPixels});
        QCOMPARE(fullBudget.characters, uint64_t{rawlab::kLocalMaskMaxStackRasterDataChars});

        // 仅物体蒙版
        LocalMaskStackState onlyObj;
        onlyObj.layers.push_back(makeRasterLayer(makeRaster(1024, 1024, QStringLiteral("sam2.1-small/object/1;edge=birefnet-1024"))));
        QVERIFY(rawlab::selectsOnlyObjects(onlyObj));
        QVERIFY(rawlab::hasRoomForObjectMask(onlyObj));

        // 同时有物体和主体蒙版 -> false
        LocalMaskStackState mixed = onlyObj;
        mixed.layers.push_back(makeRasterLayer(makeRaster(1024, 1024, QStringLiteral("birefnet-lite-1024/subject/1"))));
        QVERIFY(!rawlab::selectsOnlyObjects(mixed));

        // 只有主体 -> false
        LocalMaskStackState onlySub;
        onlySub.layers.push_back(makeRasterLayer(makeRaster(1024, 1024, QStringLiteral("birefnet-lite-1024/subject/1"))));
        QVERIFY(!rawlab::selectsOnlyObjects(onlySub));

        // 16 层满 -> hasRoom false
        LocalMaskStackState sixteen;
        for (size_t i = 0u; i < rawlab::kLocalMaskMaxLayers; ++i) {
            sixteen.layers.push_back(LocalMaskLayerState{});
        }
        QVERIFY(!rawlab::hasRoomForObjectMask(sixteen));

        // 像素额度满（2 * 2048*2048 = 8388608）-> 剩余 0 < 512*512 -> false
        LocalMaskStackState pixelFull;
        pixelFull.layers.push_back(makeRasterLayer(makeRaster(2048, 2048, QStringLiteral("sam2.1-small/object/1"))));
        pixelFull.layers.push_back(makeRasterLayer(makeRaster(2048, 2048, QStringLiteral("sam2.1-small/object/1"))));
        QCOMPARE(rawlab::freeRasterBudget(pixelFull).pixels, uint64_t{0});
        QVERIFY(!rawlab::hasRoomForObjectMask(pixelFull));

        // 字符额度剩余 < 32768 -> false
        LocalMaskStackState charFull;
        charFull.layers.push_back(makeRasterLayer(makeRaster(64, 64, QStringLiteral("sam2.1-small/object/1"), 260000)));
        charFull.layers.push_back(makeRasterLayer(makeRaster(64, 64, QStringLiteral("sam2.1-small/object/1"), 260000)));
        charFull.layers.push_back(makeRasterLayer(makeRaster(64, 64, QStringLiteral("sam2.1-small/object/1"), 110000)));
        QVERIFY(rawlab::freeRasterBudget(charFull).characters < 32768u);
        QVERIFY(!rawlab::hasRoomForObjectMask(charFull));
    }
};

QTEST_GUILESS_MAIN(ObjectSelectScenarioTests)
#include "object_select_scenario_tests.moc"
