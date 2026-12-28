#pragma once

#include "Generated/Version.g.h"

#include <QDateTime>
#include <QObject>
#include <QStringList>
#include <QThread>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <functional>
#include <memory>
#include <optional>

namespace rawlab {

// 以下两条规则与 Android 的 UpdateRelease.kt 相同。
// 只认比 current 新的正式发布，并且要带有 Linux 安装包。返回三段的版本号，没有可用的新版本时返回空串。
QString selectRelease(const QString& tag, bool draft, bool prerelease, const QStringList& assets, const QString& current);
bool shouldCheckForUpdate(bool manual, bool automatic, qint64 lastAttempt, qint64 now);

struct UpdateServices {
    QString statePath;
    QUrl endpoint{QStringLiteral("https://api.github.com/repos/dancancer/RawLab/releases/latest")};
    QString currentVersion = QString::fromUtf8(generated::kVersion.data(), static_cast<qsizetype>(generated::kVersion.size()));
    std::function<qint64()> now = &QDateTime::currentSecsSinceEpoch;
    int timeoutMs = 15000;
};

// 查询 GitHub 上有没有更新的版本。只提示并给出发布页的地址，不下载也不替换任何文件。
// 由 App/main.cpp 在启动后触发自动检查，这个类自己不会联网，所以测试里加载主窗口是安全的。
class UpdateController : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool automatic READ automatic WRITE setAutomatic NOTIFY changed)
    Q_PROPERTY(Status status READ status NOTIFY changed)
    Q_PROPERTY(QString availableVersion READ availableVersion NOTIFY changed)
    Q_PROPERTY(QUrl releaseUrl READ releaseUrl NOTIFY changed)

public:
    enum class Status { Unchecked, Checking, Current, Available, Failed };
    Q_ENUM(Status)

    explicit UpdateController(QObject* parent = nullptr);
    explicit UpdateController(UpdateServices services, QObject* parent = nullptr);
    ~UpdateController() override;

    bool automatic() const noexcept { return automatic_; }
    void setAutomatic(bool automatic);
    Status status() const noexcept { return status_; }
    QString availableVersion() const { return availableVersion_; }  // 空串表示不知道有新版本；检查失败不会清掉它
    QUrl releaseUrl() const;

    // 自动检查受开关和 24 小时的间隔限制，手动检查不受。
    Q_INVOKABLE void check(bool manual);

signals:
    void changed();

private:
    void finish(const std::optional<QString>& found);
    void stopThread();

    UpdateServices services_;
    bool automatic_ = true;
    qint64 lastAttempt_ = 0;
    Status status_ = Status::Unchecked;
    QString availableVersion_;
    std::unique_ptr<QThread> thread_;
};

}  // namespace rawlab
