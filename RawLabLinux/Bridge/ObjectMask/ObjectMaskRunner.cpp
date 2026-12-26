#include "ObjectMaskRunner.h"
#include "../SubjectMask/SubjectMaskLensMark.h"

#include <QMetaObject>
#include <QPointer>

#include <algorithm>

namespace rawlab {
namespace {

bool isCancelled(const SubjectMaskCancel& request) noexcept {
    return request && request->load(std::memory_order_acquire);
}

}  // namespace

ObjectMaskRunner::ObjectMaskRunner(
    std::shared_ptr<ObjectMaskCore> core,
    Report report,
    std::function<void()> onModelDamaged,
    int settleDelayMs,
    QObject* parent
)
    : QObject(parent),
      core_(std::move(core)),
      report_(std::move(report)),
      onModelDamaged_(std::move(onModelDamaged)),
      settleDelayMs_(std::max(0, settleDelayMs)),
      queue_(std::make_unique<AiTaskQueue>()),
      pictureQueue_(std::make_unique<AiTaskQueue>()) {
    settleTimer_.setSingleShot(true);
    connect(&settleTimer_, &QTimer::timeout, this, [this] {
        if (!pendingSettle_) return;
        const ObjectSelectState::Ticket ticket = *pendingSettle_;
        pendingSettle_.reset();
        if (report_) {
            report_([ticket](ObjectSelectState& s) { return s.settled(ticket); });
        }
    });
}

ObjectMaskRunner::~ObjectMaskRunner() {
    settleTimer_.stop();
    cancelAll();
    // AiTaskQueue 析构会清空排队任务：必须先取消并停掉两个队列，再同步关闭核心会话。
    pictureQueue_.reset();
    queue_.reset();
    if (core_) core_->close();
}

void ObjectMaskRunner::perform(
    const ObjectSelectState::Effect& effect,
    const PictureRequest& picture,
    const std::string& deviceId,
    const ObjectRasterBudget& freeBudget,
    const FineDirectoriesProvider& fineDirectories
) {
    switch (effect.kind) {
        case ObjectSelectState::EffectKind::Open:
            performOpen(effect.ticket, picture, deviceId);
            return;
        case ObjectSelectState::EffectKind::Select: {
            const SubjectMaskCancel request = beginRequest();
            const auto ticket = effect.ticket;
            const auto prompt = effect.prompt;
            queue_->post([this, request, ticket, prompt, core = core_] {
                ObjectMaskAnswer answer;
                if (isCancelled(request)) answer.failure = ObjectMaskFailure::Cancelled;
                else answer = core->select(prompt, request);
                const auto result = toSelectionResult(request, answer);
                finishRequest(request, [ticket, result](ObjectSelectState& s) {
                    return s.selected(ticket, result);
                });
            });
            return;
        }
        case ObjectSelectState::EffectKind::Settle:
            pendingSettle_ = effect.ticket;
            settleTimer_.start(settleDelayMs_);
            return;
        case ObjectSelectState::EffectKind::Refine: {
            const SubjectMaskCancel request = beginRequest();
            refining_ = request;
            const auto ticket = effect.ticket;
            const auto prompt = effect.prompt;
            queue_->post([this, request, ticket, prompt, freeBudget, fineDirectories, core = core_] {
                ObjectMaskAnswer answer;
                if (isCancelled(request)) {
                    answer.failure = ObjectMaskFailure::Cancelled;
                } else {
                    const auto dirs = fineDirectories ? fineDirectories() : std::array<std::string, kSubjectMaskLevelCount>{};
                    answer = core->refine(prompt, freeBudget, dirs, request);
                    if (!answer.failure && answer.selection && answer.selection->raster) {
                        answer.selection->raster = withSubjectLensMark(*answer.selection->raster, ticket.photo.lens);
                    }
                }
                const auto result = toSelectionResult(request, answer);
                finishRequest(request, [ticket, result](ObjectSelectState& s) {
                    return s.refined(ticket, result);
                });
            });
            return;
        }
        case ObjectSelectState::EffectKind::CancelRefine:
            settleTimer_.stop();
            pendingSettle_.reset();
            if (auto r = refining_.lock()) r->store(true, std::memory_order_release);
            return;
        case ObjectSelectState::EffectKind::Cancel:
            settleTimer_.stop();
            pendingSettle_.reset();
            cancelAll();
            return;
        case ObjectSelectState::EffectKind::Idle:
            queue_->post([core = core_] { core->idle(); });
            return;
        case ObjectSelectState::EffectKind::Close:
            queue_->post([core = core_] { core->close(); });
            return;
        case ObjectSelectState::EffectKind::Write:
            Q_ASSERT_X(false, "ObjectMaskRunner::perform", "write is handled by the controller");
            return;
    }
}

void ObjectMaskRunner::performOpen(
    const ObjectSelectState::Ticket& ticket,
    const PictureRequest& picture,
    const std::string& deviceId
) {
    struct OpenState {
        QString modelDirectory;
        bool checkFailed = false;
    };
    const SubjectMaskCancel request = beginRequest();
    auto openState = std::make_shared<OpenState>();
    const QPointer<ObjectMaskRunner> guard(this);

    // 核对模型（含首用全量 SHA-256）与出图并行；校验失败时立刻取消出图，不等解码结束。
    queue_->post([this, guard, request, ticket, deviceId, openState, core = core_] {
        if (isCancelled(request)) {
            openState->checkFailed = true;
            finishRequest(request, [ticket](ObjectSelectState& s) {
                return s.opened(ticket, ObjectMaskFailure::Cancelled);
            });
            return;
        }
        const ObjectMaskReady ready = core->checkReady(deviceId);
        if (ready.failure) {
            openState->checkFailed = true;
            request->store(true, std::memory_order_release);
            const auto failure = *ready.failure;
            const bool damaged = ready.modelDamaged;
            QMetaObject::invokeMethod(this, [this, guard, request, ticket, failure, damaged] {
                if (!guard) return;
                running_.erase(std::remove(running_.begin(), running_.end(), request), running_.end());
                if (damaged && onModelDamaged_) onModelDamaged_();
                if (report_) {
                    report_([ticket, failure](ObjectSelectState& s) { return s.opened(ticket, failure); });
                }
            }, Qt::QueuedConnection);
            return;
        }
        openState->modelDirectory = ready.modelDirectory;
    });

    if (!picture) {
        queue_->post([this, request, ticket, openState] {
            if (openState->checkFailed) return;
            finishRequest(request, [ticket](ObjectSelectState& s) {
                return s.opened(ticket, ObjectMaskFailure::Failed);
            });
        });
        return;
    }

    picture(request, [this, guard, request, ticket, deviceId, openState, core = core_](QImage image) {
        if (!guard) return;
        queue_->post([this, request, ticket, deviceId, openState, core, image = std::move(image)] {
            if (openState->checkFailed) return;
            std::optional<ObjectMaskFailure> failure;
            if (isCancelled(request)) {
                failure = ObjectMaskFailure::Cancelled;
            } else if (openState->modelDirectory.isEmpty()) {
                failure = ObjectMaskFailure::ModelMissing;
            } else {
                const ObjectMaskAnswer answer = core->open(image, openState->modelDirectory, deviceId, request);
                failure = isCancelled(request) ? std::optional<ObjectMaskFailure>(ObjectMaskFailure::Cancelled)
                                               : answer.failure;
            }
            finishRequest(request, [ticket, failure](ObjectSelectState& s) {
                return s.opened(ticket, failure);
            });
        });
    });
}

void ObjectMaskRunner::postOnSessionQueue(std::function<void()> task) {
    if (queue_) queue_->post(std::move(task));
}

void ObjectMaskRunner::postPictureTask(std::function<void()> task) {
    if (pictureQueue_) pictureQueue_->post(std::move(task));
}

SubjectMaskCancel ObjectMaskRunner::beginRequest() {
    auto request = std::make_shared<std::atomic<bool>>(false);
    running_.push_back(request);
    return request;
}

void ObjectMaskRunner::cancelAll() {
    for (const auto& request : running_) {
        if (request) request->store(true, std::memory_order_release);
    }
}

void ObjectMaskRunner::finishRequest(const SubjectMaskCancel& request, Change change) {
    const QPointer<ObjectMaskRunner> guard(this);
    QMetaObject::invokeMethod(this, [this, guard, request, change = std::move(change)] {
        if (!guard) return;
        running_.erase(std::remove(running_.begin(), running_.end(), request), running_.end());
        if (report_) report_(change);
    }, Qt::QueuedConnection);
}

ObjectSelectState::SelectionResult ObjectMaskRunner::toSelectionResult(
    const SubjectMaskCancel& request,
    const ObjectMaskAnswer& answer
) {
    if (isCancelled(request)) return ObjectMaskFailure::Cancelled;
    if (answer.failure) return *answer.failure;
    return answer.selection;
}

}  // namespace rawlab
