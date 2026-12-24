#pragma once

#include "../../Tether/CameraTetherSession.h"
#include "CameraPhotoModel.h"
#include "CameraProblem.h"

#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <functional>
#include <memory>

namespace rawlab {

class SonyAccessStore;

// 一种连接方式（USB 或 Sony Wi-Fi）在界面上的样子：把 CameraTetherSession 的状态和信号变成属性，
// 把按钮变成会话命令。两种方式各有一个实例，互不影响。
class CameraLink : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by CameraWorkspaceController")
    Q_PROPERTY(bool wifi READ wifi CONSTANT)
    Q_PROPERTY(QString phase READ phase NOTIFY statusChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY statusChanged)
    Q_PROPERTY(bool supported READ supported NOTIFY noticesChanged)
    Q_PROPERTY(QString cameraName READ cameraName NOTIFY statusChanged)
    Q_PROPERTY(bool canPressShutter READ canPressShutter NOTIFY statusChanged)
    Q_PROPERTY(bool canPreview READ canPreview NOTIFY statusChanged)
    Q_PROPERTY(bool capturing READ capturing NOTIFY statusChanged)
    Q_PROPERTY(bool liveView READ liveView NOTIFY statusChanged)
    Q_PROPERTY(QString liveViewProblem READ liveViewProblem NOTIFY statusChanged)
    Q_PROPERTY(int importDone READ importDone NOTIFY statusChanged)
    Q_PROPERTY(int importTotal READ importTotal NOTIFY statusChanged)
    Q_PROPERTY(QString importName READ importName NOTIFY statusChanged)
    Q_PROPERTY(double importProgress READ importProgress NOTIFY statusChanged)

    Q_PROPERTY(QVariantList cameras READ cameras NOTIFY camerasChanged)
    Q_PROPERTY(CameraPhotoModel* photos READ photos CONSTANT)
    Q_PROPERTY(bool listed READ listed NOTIFY listedChanged)
    Q_PROPERTY(QString listProblem READ listProblem NOTIFY listedChanged)
    // 要给用户看的卡片，从上到下。每张是 {kind, tone, title, steps}，tone 为 problem / done / neutral。
    Q_PROPERTY(QVariantList notices READ notices NOTIFY noticesChanged)

    Q_PROPERTY(QImage liveFrame READ liveFrame NOTIFY liveFrameChanged)
    Q_PROPERTY(QString latestShot READ latestShot NOTIFY latestShotChanged)
    Q_PROPERTY(QString heldPhoto READ heldPhoto NOTIFY heldPhotoChanged)
    Q_PROPERTY(QString heldReason READ heldReason NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap accessPrompt READ accessPrompt NOTIFY accessPromptChanged)
    Q_PROPERTY(QString address READ address NOTIFY addressChanged)
    Q_PROPERTY(QImage previewImage READ previewImage NOTIFY previewChanged)
    Q_PROPERTY(QString previewName READ previewName NOTIFY previewChanged)
    Q_PROPERTY(bool previewLoading READ previewLoading NOTIFY previewChanged)
    Q_PROPERTY(bool previewFailed READ previewFailed NOTIFY previewChanged)

public:
    // access 只有 Wi-Fi 连接才有。
    CameraLink(std::unique_ptr<CameraTetherSession> session, std::shared_ptr<SonyAccessStore> access, QObject* parent = nullptr);
    ~CameraLink() override;

    bool wifi() const { return access_ != nullptr; }
    QString phase() const;
    bool connected() const;
    bool supported() const { return supported_; }  // 查找过一次才知道这个版本带不带 USB 支持
    QString cameraName() const;
    bool canPressShutter() const { return status_.camera.canPressShutter; }
    bool canPreview() const { return status_.camera.canPreview; }
    bool capturing() const { return status_.phase == CameraPhase::Capturing; }  // 正在断开时也如实反映，phase 则是 "leaving"
    bool liveView() const { return status_.liveView; }
    QString liveViewProblem() const { return liveViewProblem_; }
    int importDone() const { return status_.importDone; }
    int importTotal() const { return status_.importTotal; }
    QString importName() const { return status_.importName; }
    double importProgress() const;

    QVariantList cameras() const { return cameras_; }
    CameraPhotoModel* photos() { return &photos_; }
    bool listed() const { return listed_; }
    QString listProblem() const { return listProblem_; }
    QString problem() const { return problem_.title; }
    QStringList problemSteps() const { return problem_.steps; }
    QString result() const { return result_; }
    QString recovery() const { return recovery_; }
    QVariantList notices() const;
    QImage liveFrame() const { return liveFrame_; }
    QString latestShot() const { return latestShot_; }
    QString heldPhoto() const { return heldPhoto_; }
    QString heldReason() const { return status_.phase == CameraPhase::HoldingCapture ? describeCameraProblem(status_.error, wifi()).title : QString(); }
    QVariantMap accessPrompt() const { return accessPrompt_; }
    QString address() const { return address_; }
    QImage previewImage() const { return previewImage_; }
    QString previewName() const { return previewName_; }
    bool previewLoading() const { return previewLoading_; }
    bool previewFailed() const { return previewFailed_; }

    bool closed() const { return status_.phase == CameraPhase::Closed; }
    // 没能存下来的联机照片。一直留到用户关掉，后面的照片存成功也不会清除。没有时标题为空。
    CameraProblem unsavedShots(bool quitting = false) const;
    void setAddress(const QString& address);
    void setImportFolder(const QString& folder) { session_->setImportFolder(folder); }
    void recoverInterruptedImports() { session_->recoverInterruptedImports(); }
    void shutdown() { session_->shutdown(); }

    Q_INVOKABLE void findCameras();
    Q_INVOKABLE void connectToCamera(int index);
    Q_INVOKABLE void connectToAddress(const QString& address);
    Q_INVOKABLE void reconnect();
    Q_INVOKABLE void disconnectCamera();
    Q_INVOKABLE void refreshPhotos();
    Q_INVOKABLE void importSelected();
    Q_INVOKABLE void stopImport();
    Q_INVOKABLE void pressShutter();
    Q_INVOKABLE void setLiveView(bool enabled);
    Q_INVOKABLE void retryHeldPhoto();
    Q_INVOKABLE void discardHeldPhoto();
    Q_INVOKABLE void dismissNotice(const QString& kind);
    Q_INVOKABLE void clearResult();  // 导入结果只对当时的列表有意义，离开列表就收起
    Q_INVOKABLE QString countText(const QString& key, int count) const;

    // 滚动停下后告诉列表看得见的范围，缺的缩略图按这个顺序向相机要。
    Q_INVOKABLE void showRows(int first, int last);
    Q_INVOKABLE void openPreview(int row);
    Q_INVOKABLE void closePreview();

    Q_INVOKABLE void submitAccess(const QString& user, const QString& password);
    Q_INVOKABLE void cancelAccess();
    Q_INVOKABLE void forgetAccess();

signals:
    void statusChanged();
    void camerasChanged();
    void listedChanged();
    void noticesChanged();
    void liveFrameChanged();
    void latestShotChanged();
    void heldPhotoChanged();
    void accessPromptChanged();
    void addressChanged();
    void previewChanged();
    // 联机拍到的一张已经保存。
    void shotSaved(const QString& path);

private:
    void followStatus();
    void fail(const CameraError& error);
    void failShot(const QString& name, const CameraError& error);
    void setProblem(const CameraProblem& problem);
    void connectTo(const CameraPort& port);
    void setAccessPrompt(const QVariantMap& prompt);
    void savedOriginal(const ImportedOriginal& original);
    void summarize(const CameraImportSummary& summary);
    void requestThumbnails();

    std::unique_ptr<CameraTetherSession> session_;
    const std::shared_ptr<SonyAccessStore> access_;
    CameraTetherStatus status_;
    CameraPort lastPort_;
    QVector<CameraPort> ports_;
    QVariantList cameras_;
    CameraPhotoModel photos_;
    bool listed_ = false;
    bool supported_ = true;
    QString listProblem_;
    bool fromCard_ = false;  // 紧接着的 photoImported / photoFailed 属于卡内导入
    bool connecting_ = false;  // 已经要求连接，会话还没给出结果；它可能还在等上次中断的导入收尾
    bool rejoining_ = false;   // 正在重新查找刚才那台相机，找到就接着连接
    bool leaving_ = false;   // 已经要求断开，会话还在收最后的照片
    QPair<int, int> visibleRows_{0, -1};
    CameraProblem problem_;  // 最近一次操作的失败，下一次操作时清掉
    QStringList unsavedNames_;
    QVector<CameraErrorCode> unsavedReasons_;
    QString result_;
    QStringList resultSteps_;
    bool resultIncomplete_ = false;
    QString recovery_;  // 补存了上次中断的照片：一直留到用户看见并关掉
    bool recoveryDamaged_ = false;
    QImage liveFrame_;
    QString latestShot_;
    QString heldPhoto_;
    QString unstoredPhoto_;
    QString liveViewProblem_;
    QVariantMap accessPrompt_;
    QString address_;
    QImage previewImage_;
    QString previewName_;
    std::optional<CardPhoto> previewPhoto_;
    bool previewLoading_ = false;
    bool previewFailed_ = false;  // 相机没给大图，最多只能放大缩略图
};

}  // namespace rawlab
