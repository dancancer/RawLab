#pragma once

#include "SonySshTunnel.h"

#include <QHash>
#include <QString>
#include <QVector>

#include <mutex>
#include <optional>

namespace rawlab {

// 确认过的相机密钥和登录名。可以在任何线程调用。
//
// 磁盘上只有地址、指纹和用户名；密码只在内存里，退出 RawLab 后要重新输入。
// Sony 相机作热点时地址都一样，所以同一地址可以记住多台相机，靠指纹区分。
class SonyAccessStore {
public:
    explicit SonyAccessStore(QString file);

    // 界面提交的登录信息，下一次连接这个地址时使用。
    void submit(const QString& host, const SonyLogin& login);
    std::optional<SonyLogin> submitted(const QString& host) const;
    // 登录成功后才记住。
    void remember(const QString& host, const SonyLogin& login);
    // 登录被拒：扔掉不对的密码，已经记住的指纹和用户名保留。
    void rejectPassword(const QString& host);
    QVector<SonyLogin> known(const QString& host);
    void forget(const QString& host);

private:
    void load();
    void save() const;

    const QString file_;
    mutable std::mutex mutex_;
    bool loaded_ = false;
    QHash<QString, QVector<SonyLogin>> known_;
    QHash<QString, SonyLogin> submitted_;
};

}  // namespace rawlab
