#pragma once

#include "SubjectMaskCore.h"
#include "SubjectMaskModels.h"
#include "SubjectMaskState.h"
#include "../AiDenoise/AiTaskQueue.h"

#include <QObject>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

namespace rawlab {

class DevelopController;
class LocalToolsController;

struct SubjectMaskServices {
    std::shared_ptr<SubjectMaskCore> core;
    SubjectMaskModels::Descriptors descriptors;
    AiModelDownloadOptions download{};

    static SubjectMaskServices production();
};

// 把“选择主体”的状态接到界面、后台线程和照片上；规则都在 SubjectMaskState 里。
class SubjectMaskController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by LocalToolsController")

    Q_PROPERTY(bool canSelect READ canSelect NOTIFY changed)
    Q_PROPERTY(bool idle READ idle NOTIFY changed)
    Q_PROPERTY(bool needsModel READ needsModel NOTIFY changed)
    Q_PROPERTY(QString progressText READ progressText NOTIFY changed)
    Q_PROPERTY(double progress READ progress NOTIFY changed)
    Q_PROPERTY(QString noticeText READ noticeText NOTIFY changed)
    Q_PROPERTY(bool deviceMissing READ deviceMissing NOTIFY changed)
    // 主窗口有对话框开着，由界面写入。
    Q_PROPERTY(bool dialogOpen MEMBER dialogOpen_ NOTIFY dialogOpenChanged)
    // 蒙版面板开着，由界面写入。
    Q_PROPERTY(bool panelOpen MEMBER panelOpen_ NOTIFY panelOpenChanged)

    Q_PROPERTY(QString modelsText READ modelsText NOTIFY changed)
    Q_PROPERTY(bool canRemoveModels READ canRemoveModels NOTIFY changed)
    Q_PROPERTY(bool removeFailed READ removeFailed NOTIFY changed)
    Q_PROPERTY(QString removeConfirmText READ removeConfirmText NOTIFY changed)

public:
    SubjectMaskController(LocalToolsController* tools, DevelopController* owner);
    ~SubjectMaskController() override;

    const SubjectMaskState& state() const noexcept { return state_; }
    bool canSelect() const { return state_.canSelect(); }
    bool idle() const noexcept { return state_.phase() == SubjectMaskPhase::Idle; }
    bool needsModel() const noexcept { return state_.phase() == SubjectMaskPhase::NeedsModel; }
    QString progressText() const;
    double progress() const noexcept;  // 小于 0 表示没有可用的总量
    QString noticeText() const;
    bool deviceMissing() const noexcept { return state_.notice() == SubjectMaskNotice::DeviceMissing; }

    QString modelsText() const;  // 模型占用的空间；一个都没有时为空
    bool canRemoveModels() const noexcept;
    bool removeFailed() const noexcept { return removeFailed_; }
    QString removeConfirmText() const;

    Q_INVOKABLE void select() { state_.select(SubjectMaskTarget::Subject); }
    Q_INVOKABLE void selectBackground() { state_.select(SubjectMaskTarget::Background); }
    Q_INVOKABLE void download() { state_.download(); }
    Q_INVOKABLE void cancel() { state_.cancel(); }
    Q_INVOKABLE void refreshModels();
    Q_INVOKABLE void removeModels();

    void showStackFullNotice() { state_.showStackFullNotice(); }
    void clearStackFullNotice() { state_.clearStackFullNotice(); }
    void setServices(SubjectMaskServices services);

signals:
    void changed();
    void dialogOpenChanged();
    void panelOpenChanged();

private:
    void sync();
    void settle();
    void startDetect(SubjectMaskLevel limit, const SubjectMaskCancel& cancel);
    void startDownload(SubjectMaskLevel level, const SubjectMaskCancel& cancel);
    void postModelTask(bool remove);
    const SubjectMaskServices& services();
    std::shared_ptr<SubjectMaskModels> models();
    AiTaskQueue& queue();
    QString text(const char* key, const QStringList& values = {}) const;

    LocalToolsController* tools_;
    DevelopController* owner_;
    std::optional<SubjectMaskServices> services_;  // 用到时才建，启动应用不为它读目录、开线程
    std::shared_ptr<SubjectMaskModels> models_;
    QString modelsRoot_;
    SubjectMaskState state_;
    SubjectMaskCancel cancel_;
    bool dialogOpen_ = false;
    bool panelOpen_ = false;
    uint64_t modelBytes_ = 0u;
    bool removing_ = false;
    bool removeFailed_ = false;
    QTimer writeTimer_;
    std::unique_ptr<AiTaskQueue> queue_;  // 识别、下载、删除排成一队：删除时不会有识别正用着模型文件
};

}  // namespace rawlab
