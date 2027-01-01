#pragma once

#include "AutoAdjustTypes.h"
#include "../EditHistoryLedger.h"

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

namespace rawlab {

class DevelopController;

// 自动调整（魔法棒）控制器：负责资格判断、后台估算调度、中途作废与真实取消、
// 单步撤销提交以及无障碍/悬停文案。
class AutoAdjustController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by DevelopController")

    Q_PROPERTY(bool running READ running NOTIFY stateChanged)
    Q_PROPERTY(bool canRun READ canRun NOTIFY stateChanged)
    Q_PROPERTY(QString disabledReason READ disabledReason NOTIFY stateChanged)
    Q_PROPERTY(QString tooltipText READ tooltipText NOTIFY stateChanged)
    Q_PROPERTY(QString accessibleName READ accessibleName NOTIFY stateChanged)
    Q_PROPERTY(QString accessibleDescription READ accessibleDescription NOTIFY stateChanged)
    Q_PROPERTY(bool hasError READ hasError NOTIFY stateChanged)

public:
    using TestOperation = std::function<AutoAdjustResult(
        const AutoAdjustJob& job,
        const std::shared_ptr<std::atomic<bool>>& cancelFlag
    )>;

    explicit AutoAdjustController(DevelopController* owner);
    ~AutoAdjustController() override;

    bool running() const noexcept { return running_; }
    bool canRun() const;
    QString disabledReason() const;
    QString tooltipText() const;
    QString accessibleName() const;
    QString accessibleDescription() const;
    bool hasError() const noexcept { return !lastErrorMessage_.isEmpty(); }

    Q_INVOKABLE void trigger();
    Q_INVOKABLE void cancel();

    void handleWorkerResult(const AutoAdjustResult& result);

    // 仅供测试注入可阻塞/模拟失败与取消的估算实现。
    void setTestOperation(TestOperation op);

signals:
    void stateChanged();

private:
    void connectOwnerSignals();
    bool isContextEligibleForApply() const;
    void onAdjustmentsOrEpochChanged();
    void onBlockingStateChanged();
    void onOwnerErrorMessageChanged();

    DevelopController* owner_ = nullptr;
    bool running_ = false;
    uint64_t nextRequestId_ = 0u;
    uint64_t activeRequestId_ = 0u;
    uint64_t cancelEpoch_ = 0u;
    uint64_t activePhotoEpoch_ = 0u;
    uint64_t activeEditGeneration_ = 0u;
    QString activePath_;
    bool activeIsRaster_ = false;
    EditableSnapshot activeSnapshot_{};
    QString lastErrorMessage_;

    TestOperation testOperation_;
    std::shared_ptr<std::atomic<bool>> activeTestCancelFlag_;
};

}  // namespace rawlab
