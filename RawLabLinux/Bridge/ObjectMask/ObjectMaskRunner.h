#pragma once

#include "ObjectMaskCore.h"
#include "ObjectSelectState.h"
#include "../AiDenoise/AiTaskQueue.h"
#include "../SubjectMask/SubjectMaskTypes.h"

#include <QImage>
#include <QObject>
#include <QTimer>

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rawlab {

// 照着 ObjectSelectState 的要求排队、取消、计时，再把结果报告给它。
// 除了底图渲染回调，都在主线程上使用。
class ObjectMaskRunner : public QObject {
    Q_OBJECT

public:
    using Change = std::function<std::vector<ObjectSelectState::Effect>(ObjectSelectState&)>;
    using Report = std::function<void(const Change&)>;
    using PictureDeliver = std::function<void(QImage)>;
    using PictureRequest = std::function<void(const SubjectMaskCancel&, PictureDeliver)>;
    using FineDirectoriesProvider = std::function<std::array<std::string, kSubjectMaskLevelCount>()>;

    ObjectMaskRunner(
        std::shared_ptr<ObjectMaskCore> core,
        Report report,
        std::function<void()> onModelDamaged = {},
        int settleDelayMs = 300,
        QObject* parent = nullptr
    );
    ~ObjectMaskRunner() override;

    void setSettleDelayMs(int ms) noexcept { settleDelayMs_ = ms; }

    // Write 由客户端自己做，不能传进来。
    void perform(
        const ObjectSelectState::Effect& effect,
        const PictureRequest& picture,
        const std::string& deviceId,
        const ObjectRasterBudget& freeBudget,
        const FineDirectoriesProvider& fineDirectories
    );

    // 排到与会话同一个串行队列上执行（用于删除模型等需要等 close 完成的文件操作）。
    void postOnSessionQueue(std::function<void()> task);
    // 排到独立的底图渲染队列上执行，与会话队列的模型校验并行。
    void postPictureTask(std::function<void()> task);

private:
    void performOpen(
        const ObjectSelectState::Ticket& ticket,
        const PictureRequest& picture,
        const std::string& deviceId
    );
    SubjectMaskCancel beginRequest();
    void cancelAll();
    void finishRequest(const SubjectMaskCancel& request, Change change);
    static ObjectSelectState::SelectionResult toSelectionResult(
        const SubjectMaskCancel& request,
        const ObjectMaskAnswer& answer
    );

    std::shared_ptr<ObjectMaskCore> core_;
    Report report_;
    std::function<void()> onModelDamaged_;
    int settleDelayMs_ = 300;
    std::unique_ptr<AiTaskQueue> queue_;
    std::unique_ptr<AiTaskQueue> pictureQueue_;
    std::vector<SubjectMaskCancel> running_;
    std::weak_ptr<std::atomic<bool>> refining_;
    QTimer settleTimer_;
    std::optional<ObjectSelectState::Ticket> pendingSettle_;
};

}  // namespace rawlab
