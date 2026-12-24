#pragma once

#include "CameraLink.h"

#include <QObject>
#include <QThreadPool>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <functional>
#include <memory>

namespace rawlab {

// 相机工作区：两种连接方式、它们共用的保存位置，以及退出前的收尾。
//
// 会话和设置在 start() 之后才建立，主窗口画出首帧前不会读写磁盘，也不会加载 libgphoto2。
class CameraWorkspaceController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
    Q_PROPERTY(CameraLink* usb READ usb NOTIFY readyChanged)
    Q_PROPERTY(CameraLink* wifi READ wifi NOTIFY readyChanged)
    Q_PROPERTY(QString importFolder READ importFolder NOTIFY settingsChanged)
    Q_PROPERTY(QString importFolderText READ importFolderText NOTIFY settingsChanged)
    Q_PROPERTY(bool followShots READ followShots WRITE setFollowShots NOTIFY settingsChanged)
    Q_PROPERTY(bool quitting READ quitting NOTIFY quittingChanged)
    Q_PROPERTY(QString quitProblem READ quitProblem NOTIFY quittingChanged)

public:
    // 测试用它换掉真实的相机。
    struct Sessions {
        std::unique_ptr<CameraTetherSession> usb;
        std::unique_ptr<CameraTetherSession> wifi;
        std::shared_ptr<SonyAccessStore> access;
    };
    using SessionFactory = std::function<Sessions(const CameraImportStore::Locations&)>;

    explicit CameraWorkspaceController(QObject* parent = nullptr);
    CameraWorkspaceController(CameraImportStore::Locations locations, SessionFactory factory, QObject* parent = nullptr);
    ~CameraWorkspaceController() override;

    bool ready() const { return usb_ != nullptr; }
    CameraLink* usb() const { return usb_; }
    CameraLink* wifi() const { return wifi_; }
    QString importFolder() const { return settings_.importFolder; }
    QString importFolderText() const;
    bool followShots() const { return settings_.followShots; }
    void setFollowShots(bool follow);
    bool quitting() const { return quitting_; }
    // 收尾已经结束，但最后一张照片没有存下来。用户看过之后再调用 confirmQuit。
    QString quitProblem() const { return quitProblem_; }

    // 主窗口首帧之后调用一次：建立会话，并在后台收尾上次中断的导入。
    Q_INVOKABLE void start();
    Q_INVOKABLE void chooseImportFolder(const QUrl& folder);

    // 关闭窗口前调用。返回 true 表示可以立刻退出；否则等 quitReady。
    // 有照片还没存下来时返回 false 且不开始退出，由用户先处理那张照片。
    Q_INVOKABLE bool requestQuit();
    Q_INVOKABLE void confirmQuit() { emit quitReady(); }

signals:
    void readyChanged();
    void settingsChanged();
    void quittingChanged();
    void quitReady();

private:
    struct Settings {
        QString importFolder;
        QString sonyAddress;
        bool followShots = false;
    };
    static Settings load(const CameraImportStore::Locations& locations);
    void open(const Settings& settings);
    void save();
    void adopt(CameraLink* link);
    void finishQuit();

    const std::optional<CameraImportStore::Locations> locations_;
    CameraImportStore::Locations activeLocations_;
    const SessionFactory factory_;
    Settings settings_;
    CameraLink* usb_ = nullptr;
    CameraLink* wifi_ = nullptr;
    bool started_ = false;
    bool quitting_ = false;
    bool finishing_ = false;
    QString quitProblem_;
    QThreadPool files_;  // 单线程，设置按先后顺序写盘；最后声明，析构时先等它写完
};

}  // namespace rawlab
