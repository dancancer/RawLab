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
    Q_PROPERTY(QString cameraName READ cameraName NOTIFY statusChanged)
    Q_PROPERTY(bool canPressShutter READ canPressShutter NOTIFY statusChanged)
    Q_PROPERTY(bool canPreview READ canPreview NOTIFY statusChanged)
    Q_PROPERTY(bool liveView READ liveView NOTIFY statusChanged)
    Q_PROPERTY(int importDone READ importDone NOTIFY statusChanged)
    Q_PROPERTY(int importTotal READ importTotal NOTIFY statusChanged)
    Q_PROPERTY(QString importName READ importName NOTIFY statusChanged)
    Q_PROPERTY(double importProgress READ importProgress NOTIFY statusChanged)

    Q_PROPERTY(QVariantList cameras READ cameras NOTIFY camerasChanged)
    Q_PROPERTY(CameraPhotoModel* photos READ photos CONSTANT)
    Q_PROPERTY(bool listed READ listed NOTIFY listedChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY problemChanged)
    Q_PROPERTY(QStringList problemSteps READ problemSteps NOTIFY problemChanged)
    Q_PROPERTY(QString notice READ notice NOTIFY problemChanged)

    Q_PROPERTY(QImage liveFrame READ liveFrame NOTIFY liveFrameChanged)
    Q_PROPERTY(QString latestShot READ latestShot NOTIFY latestShotChanged)
    Q_PROPERTY(QString heldPhoto READ heldPhoto NOTIFY heldPhotoChanged)
    Q_PROPERTY(QVariantMap accessPrompt READ accessPrompt NOTIFY accessPromptChanged)
    Q_PROPERTY(QString address READ address NOTIFY addressChanged)
    Q_PROPERTY(QImage previewImage READ previewImage NOTIFY previewChanged)
    Q_PROPERTY(QString previewName READ previewName NOTIFY previewChanged)
    Q_PROPERTY(bool previewLoading READ previewLoading NOTIFY previewChanged)

public:
    // access 只有 Wi-Fi 连接才有。
    CameraLink(std::unique_ptr<CameraTetherSession> session, std::shared_ptr<SonyAccessStore> access, QObject* parent = nullptr);
    ~CameraLink() override;

    bool wifi() const { return access_ != nullptr; }
    QString phase() const;
    bool connected() const;
    QString cameraName() const;
    bool canPressShutter() const { return status_.camera.canPressShutter; }
    bool canPreview() const { return status_.camera.canPreview; }
    bool liveView() const { return status_.liveView; }
    int importDone() const { return status_.importDone; }
    int importTotal() const { return status_.importTotal; }
    QString importName() const { return status_.importName; }
    double importProgress() const;

    QVariantList cameras() const { return cameras_; }
    CameraPhotoModel* photos() { return &photos_; }
    bool listed() const { return listed_; }
    QString problem() const { return problem_.title; }
    QStringList problemSteps() const { return problem_.steps; }
    QString notice() const { return notice_.isEmpty() ? recovery_ : notice_; }
    QImage liveFrame() const { return liveFrame_; }
    QString latestShot() const { return latestShot_; }
    QString heldPhoto() const { return heldPhoto_; }
    QVariantMap accessPrompt() const { return accessPrompt_; }
    QString address() const { return address_; }
    QImage previewImage() const { return previewImage_; }
    QString previewName() const { return previewName_; }
    bool previewLoading() const { return previewLoading_; }

    bool closed() const { return status_.phase == CameraPhase::Closed; }
    QString unsavedShot() const { return unsavedShot_; }  // 最近一次快门的照片没能存下来时的说明，否则为空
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
    Q_INVOKABLE void dismissProblem();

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
    void problemChanged();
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
    void failShot(const CameraError& error);
    void setProblem(const CameraProblem& problem);
    void setNotice(const QString& notice);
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
    bool fromCard_ = false;  // 紧接着的 photoImported / photoFailed 属于卡内导入
    bool leaving_ = false;   // 已经要求断开，会话还在收最后的照片
    QPair<int, int> visibleRows_{0, -1};
    CameraProblem problem_;
    QString notice_;
    QString recovery_;  // 补存了上次中断的照片：一直留到用户看见并关掉
    QImage liveFrame_;
    QString latestShot_;
    QString heldPhoto_;
    QString failedPhoto_;
    QString unsavedShot_;
    QVariantMap accessPrompt_;
    QString address_;
    QImage previewImage_;
    QString previewName_;
    std::optional<CardPhoto> previewPhoto_;
    bool previewLoading_ = false;
};

}  // namespace rawlab
