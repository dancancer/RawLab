#include "object_test_support.h"
#include "Bridge/ObjectMask/ObjectMaskRunner.h"

#include <QImage>
#include <QTest>

#include <atomic>
#include <thread>

using object_test::BrightObjectCore;
using rawlab::ObjectMaskFailure;
using rawlab::ObjectMaskPhoto;
using rawlab::ObjectMaskRunner;
using rawlab::ObjectRasterBudget;
using rawlab::ObjectSelectState;

namespace {

QImage brightImage() {
    QImage img(240, 160, QImage::Format_RGBA8888);
    img.fill(QColor(64, 64, 64));
    for (int y = 20; y < 60; ++y) {
        for (int x = 30; x < 90; ++x) img.setPixelColor(x, y, QColor(220, 220, 220));
    }
    return img;
}

}  // namespace

class ObjectMaskRunnerTests : public QObject {
    Q_OBJECT

private slots:
    void openSelectSettleRefineAndCloseOnDestruct() {
        auto core = std::make_shared<BrightObjectCore>();
        ObjectSelectState state;
        std::optional<ObjectSelectState::Effect> lastWrite;
        const ObjectMaskPhoto photo{QStringLiteral("p.png"), 1u, QStringLiteral(";lens=off"), 0u};

        {
            std::unique_ptr<ObjectMaskRunner> runner;
            auto apply = [&](const ObjectMaskRunner::Change& fn) {
                const auto effects = fn(state);
                for (const auto& ef : effects) {
                    if (ef.kind == ObjectSelectState::EffectKind::Write) {
                        lastWrite = ef;
                        continue;
                    }
                    runner->perform(
                        ef,
                        [&](const rawlab::SubjectMaskCancel&, ObjectMaskRunner::PictureDeliver deliver) {
                            runner->postPictureTask([deliver = std::move(deliver)] { deliver(brightImage()); });
                        },
                        "gpu-0",
                        ObjectRasterBudget{8388608u, 655360u},
                        {}
                    );
                }
            };
            runner = std::make_unique<ObjectMaskRunner>(core, apply, nullptr, 30);

            apply([&](ObjectSelectState& s) { return s.open(photo, true); });
            QTRY_VERIFY(state.hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));
            QCOMPARE(core->lastDeviceId(), std::string("gpu-0"));

            apply([](ObjectSelectState& s) { return s.click(60.0 / 240.0, 40.0 / 160.0); });
            QTRY_VERIFY(state.selection().has_value() && state.selection()->hasFineEdge);
            QVERIFY(state.selection()->raster->json.value(QStringLiteral("source")).toString().endsWith(QStringLiteral(";lens=off")));

            apply([](ObjectSelectState& s) { return s.finish(); });
            QVERIFY(lastWrite.has_value());
            QVERIFY(state.mayWrite(lastWrite->ticket, photo));
            apply([&](ObjectSelectState& s) { return s.written(lastWrite->ticket); });
            QVERIFY(!state.isOpen());
            QTRY_VERIFY(!core->calls().empty() && core->calls().back() == "idle");
        }
        // 析构时必须同步关闭会话，不能因为 AiTaskQueue 丢弃任务而漏掉 close。
        const auto calls = core->calls();
        QVERIFY(!calls.empty() && calls.back() == "close");
    }

    void modelMissingDoesNotWaitForPictureAndNotifiesDamaged() {
        auto core = std::make_shared<BrightObjectCore>();
        core->onCheckReady = [](const std::string&) {
            return rawlab::ObjectMaskReady{ObjectMaskFailure::ModelMissing, {}, true};
        };
        QSemaphore pictureHold(0);
        std::atomic<bool> pictureCancelled{false};
        bool damagedNotified = false;
        ObjectSelectState state;
        const ObjectMaskPhoto photo{QStringLiteral("p.png"), 1u, QStringLiteral(";lens=off"), 0u};

        std::unique_ptr<ObjectMaskRunner> runner;
        auto apply = [&](const ObjectMaskRunner::Change& fn) {
            const auto effects = fn(state);
            for (const auto& ef : effects) {
                runner->perform(
                    ef,
                    [&](const rawlab::SubjectMaskCancel& cancel, ObjectMaskRunner::PictureDeliver deliver) {
                        runner->postPictureTask([&pictureHold, &pictureCancelled, cancel, deliver = std::move(deliver)] {
                            while (!pictureHold.tryAcquire(1, 5)) {
                                if (cancel->load(std::memory_order_acquire)) {
                                    pictureCancelled.store(true, std::memory_order_release);
                                    break;
                                }
                            }
                            deliver(QImage());
                        });
                    },
                    "",
                    ObjectRasterBudget{8388608u, 655360u},
                    {}
                );
            }
        };
        runner = std::make_unique<ObjectMaskRunner>(core, apply, [&] { damagedNotified = true; }, 30);

        apply([&](ObjectSelectState& s) { return s.open(photo, true); });
        QTRY_VERIFY(state.hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::ModelMissing));
        QVERIFY(damagedNotified);
        QTRY_VERIFY(pictureCancelled.load(std::memory_order_acquire));
        pictureHold.release();
    }

    void cancelRefineStopsRefinementAndAcceptsNewClick() {
        auto core = std::make_shared<BrightObjectCore>();
        ObjectSelectState state;
        const ObjectMaskPhoto photo{QStringLiteral("p.png"), 1u, QStringLiteral(";lens=off"), 0u};

        std::unique_ptr<ObjectMaskRunner> runner;
        auto apply = [&](const ObjectMaskRunner::Change& fn) {
            const auto effects = fn(state);
            for (const auto& ef : effects) {
                runner->perform(
                    ef,
                    [&](const rawlab::SubjectMaskCancel&, ObjectMaskRunner::PictureDeliver deliver) {
                        runner->postPictureTask([deliver = std::move(deliver)] { deliver(brightImage()); });
                    },
                    "",
                    ObjectRasterBudget{8388608u, 655360u},
                    {}
                );
            }
        };
        runner = std::make_unique<ObjectMaskRunner>(core, apply, nullptr, 20);
        apply([&](ObjectSelectState& s) { return s.open(photo, true); });
        QTRY_VERIFY(state.hint(false) == ObjectSelectState::Hint::simple(ObjectSelectState::HintKind::Draw));

        auto refineGate = core->hold("refine");
        apply([](ObjectSelectState& s) { return s.click(60.0 / 240.0, 40.0 / 160.0); });
        QTRY_VERIFY(core->calls().back() == "refine");
        // 修边缘进行中补点 -> 取消旧精修，新选择正常出结果
        apply([](ObjectSelectState& s) { return s.click(0.8, 0.8); });
        refineGate->release();
        QTRY_COMPARE(state.prompt().points.size(), size_t{2});
        QTRY_VERIFY(!state.isFinding() && state.selection().has_value() && state.selection()->hasFineEdge);
    }
};

QTEST_GUILESS_MAIN(ObjectMaskRunnerTests)
#include "object_mask_runner_tests.moc"
