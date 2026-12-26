#pragma once

#include "ObjectMaskCore.h"
#include "ObjectMaskModel.h"
#include "ObjectMaskOverlayWorker.h"
#include "ObjectMaskRunner.h"
#include "ObjectSelectState.h"
#include "../AiDenoise/AiTaskQueue.h"
#include "../GeometryOpticsTypes.h"
#include "../SubjectMask/SubjectMaskCore.h"
#include "../SubjectMask/SubjectMaskTypes.h"

#include <QImage>
#include <QObject>
#include <QRectF>
#include <QString>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace rawlab {

class DevelopController;
class LocalToolsController;

struct ObjectMaskServices {
    std::shared_ptr<ObjectMaskCore> core;
    std::optional<AiModelDescriptor> descriptor;
    bool descriptorOverridden = false;
    AiModelDownloadOptions download{};
    int settleDelayMs = 300;
    int slowDelayMs = 200;
    int writeRetryMs = 100;
    std::function<QImage(const SubjectMaskRequest&)> renderPicture;
    std::function<std::array<std::string, kSubjectMaskLevelCount>()> fineModelDirectories;
    std::function<std::string()> deviceId;

    static ObjectMaskServices production();
};

// 把「选择物体」的状态接到界面、后台线程、叠加层和照片上；规则都在 ObjectSelectState 里。
class ObjectMaskController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by LocalToolsController")

    Q_PROPERTY(bool canSelect READ canSelect NOTIFY changed)
    Q_PROPERTY(bool open READ isOpen NOTIFY changed)
    Q_PROPERTY(bool canStepBack READ canStepBack NOTIFY changed)
    Q_PROPERTY(bool canFinish READ canFinish NOTIFY changed)
    Q_PROPERTY(bool finishing READ isFinishing NOTIFY changed)
    Q_PROPERTY(bool working READ working NOTIFY changed)
    Q_PROPERTY(bool needsModel READ needsModel NOTIFY changed)
    Q_PROPERTY(bool downloading READ downloading NOTIFY changed)
    Q_PROPERTY(double downloadProgress READ downloadProgress NOTIFY changed)
    Q_PROPERTY(bool deviceMissing READ deviceMissing NOTIFY changed)
    Q_PROPERTY(QString hintText READ hintText NOTIFY changed)
    Q_PROPERTY(QString noticeText READ noticeText NOTIFY changed)
    // 照片上方「怎样移动照片」的提示。
    Q_PROPERTY(bool panTipVisible READ panTipVisible NOTIFY changed)

    // 三处撤销入口（快捷键、工具栏、编辑菜单）统一绑定这里；重做保持不动。
    Q_PROPERTY(bool canUndoStep READ canUndoStep NOTIFY changed)
    Q_PROPERTY(QString undoStepText READ undoStepText NOTIFY changed)

    // 主窗口有对话框开着，由界面写入。
    Q_PROPERTY(bool dialogOpen MEMBER dialogOpen_ NOTIFY dialogOpenChanged)

    // 模型管理对话框卡片
    Q_PROPERTY(QString modelsText READ modelsText NOTIFY changed)
    Q_PROPERTY(bool canRemoveModels READ canRemoveModels NOTIFY changed)
    Q_PROPERTY(bool removeFailed READ removeFailed NOTIFY changed)
    Q_PROPERTY(QString removeConfirmText READ removeConfirmText NOTIFY changed)

    Q_PROPERTY(quint64 overlayRevision READ overlayRevision NOTIFY overlayChanged)
    Q_PROPERTY(quint64 promptRevision READ promptRevision NOTIFY promptChanged)

public:
    ObjectMaskController(LocalToolsController* tools, DevelopController* owner);
    ~ObjectMaskController() override;

    const ObjectSelectState& state() const noexcept { return state_; }
    bool canSelect() const;
    bool isOpen() const noexcept { return state_.isOpen(); }
    bool canStepBack() const noexcept { return state_.canStepBack(); }
    bool canFinish() const noexcept { return state_.canFinish(); }
    bool isFinishing() const noexcept { return state_.isFinishing(); }
    bool working() const noexcept;
    bool needsModel() const noexcept;
    bool downloading() const noexcept;
    double downloadProgress() const noexcept;
    bool deviceMissing() const noexcept;
    QString hintText() const;
    QString noticeText() const;
    bool panTipVisible() const noexcept;

    bool canUndoStep() const;
    QString undoStepText() const;

    QString modelsText() const;
    bool canRemoveModels() const noexcept;
    bool removeFailed() const noexcept { return removeFailed_; }
    QString removeConfirmText() const;

    quint64 overlayRevision() const noexcept { return overlayRevision_; }
    quint64 promptRevision() const noexcept { return promptRevision_; }
    const QImage& overlayImage() const noexcept { return overlayImage_; }
    uint64_t overlayPhotoEpoch() const noexcept { return overlayPhotoEpoch_; }

    Q_INVOKABLE void select();
    Q_INVOKABLE void stepBack();
    Q_INVOKABLE void finish();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE bool cancelFromUi();
    Q_INVOKABLE void closeTool();
    Q_INVOKABLE void leave();
    Q_INVOKABLE void downloadModel();
    Q_INVOKABLE void undoStep();
    Q_INVOKABLE void closePanTip(bool persist = false);
    Q_INVOKABLE void refreshModels();
    Q_INVOKABLE void removeModels();

    // 供画布和内存警告调用
    void drawBox(const QRectF& box);
    void clickAt(double x, double y, std::optional<size_t> hit);
    void handleLowMemory();
    void handleOverlayFrame(const QImage& image, uint64_t photoEpoch, uint64_t overlayEpoch);

    void setServices(ObjectMaskServices services);

signals:
    void changed();
    void dialogOpenChanged();
    void overlayChanged();
    void promptChanged();

private:
    enum class DownloadPhase { Idle, Downloading, Verifying, Installing };
    enum class DownloadNotice { None, Interrupted, Unavailable, Damaged, NoSpace, NotSaved };

    struct PendingWrite {
        ObjectSelectState::Ticket ticket;
        ObjectSelection selection;
    };

    void change(const std::function<std::vector<ObjectSelectState::Effect>(ObjectSelectState&)>& fn);
    void performEffect(const ObjectSelectState::Effect& effect);
    void requestPicture(const SubjectMaskCancel& cancel, ObjectMaskRunner::PictureDeliver deliver);
    void tryWrite();
    void updateSlowTimer();
    void refreshOverlay();
    void clearOverlay();
    void cancelDownload();
    void onAdjustmentsChanged();
    void onPhotoStateChanged();
    void onGeometryUiChanged();
    void onModelDamaged();

    const ObjectMaskServices& services();
    std::shared_ptr<ObjectMaskModel> model();
    ObjectMaskRunner& runner();
    AiTaskQueue& downloadQueue();
    ObjectMaskOverlayWorker& overlayWorker();

    QString text(const char* key, const QStringList& values = {}) const;
    QString noticeMessage(ObjectSelectState::Notice notice) const;
    QString downloadNoticeMessage() const;
    static DownloadNotice mapDownloadError(AiModelErrorCode code) noexcept;
    static int megabytes(uint64_t bytes) noexcept { return static_cast<int>((bytes + 500000u) / 1000000u); }

    LocalToolsController* tools_;
    DevelopController* owner_;
    std::optional<ObjectMaskServices> services_;
    std::shared_ptr<ObjectMaskModel> model_;
    QString modelRoot_;
    std::unique_ptr<ObjectMaskRunner> runner_;
    std::unique_ptr<AiTaskQueue> downloadQueue_;
    std::unique_ptr<ObjectMaskOverlayWorker> overlayWorker_;

    ObjectSelectState state_;
    bool unsupported_ = false;
    bool slow_ = false;
    bool dialogOpen_ = false;
    bool panTipOpen_ = false;

    QTimer slowTimer_;
    QTimer writeTimer_;
    std::optional<PendingWrite> pendingWrite_;

    DownloadPhase downloadPhase_ = DownloadPhase::Idle;
    DownloadNotice downloadNotice_ = DownloadNotice::None;
    SubjectMaskCancel downloadCancel_;
    int doneMegabytes_ = 0;
    int totalMegabytes_ = 0;
    int requiredMegabytes_ = 0;

    uint64_t modelBytes_ = 0u;
    bool removing_ = false;
    bool removeFailed_ = false;

    uint64_t overlayRequestEpoch_ = 0u;
    uint64_t overlaySequence_ = 0u;
    QImage overlayImage_;
    uint64_t overlayPhotoEpoch_ = 0u;
    std::optional<GeometryState> overlayGeometry_;
    quint64 overlayRevision_ = 0u;
    quint64 promptRevision_ = 0u;
};

}  // namespace rawlab
