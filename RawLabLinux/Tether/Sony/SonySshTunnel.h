#pragma once

#include "../CameraTypes.h"

#include <QByteArray>
#include <QString>
#include <QTemporaryDir>

#include <sys/types.h>

#include <atomic>
#include <chrono>
#include <memory>

namespace rawlab {

struct SonyHostKey {
    QString type;
    QString fingerprint;  // SHA256:…
};

struct SonyLogin {
    QString fingerprint;  // 用户核对过的指纹，对不上就不会发出密码
    QString user;
    QString password;
};

// Sony 的“访问验证”要求 PTP/IP 走 SSH。这里用系统的 OpenSSH 客户端建立端口转发，不自带 SSH 库：
// 加密算法和安全更新随系统走。转发的本机一端是 0700 目录里的 Unix 套接字，其他本机用户连不上。
//
// 密码只经伪终端交给 ssh，不出现在命令行、环境变量、日志和磁盘上。
// 主机密钥由 RawLab 核对，不读写用户的 ~/.ssh。
class SonySshTunnel {
public:
    struct Options {
        QString program = QStringLiteral("ssh");
        quint16 port = 22;
        quint16 cameraPort = 15740;
        std::chrono::milliseconds timeout{20000};
    };

    explicit SonySshTunnel(Options options);
    ~SonySshTunnel();
    SonySshTunnel(const SonySshTunnel&) = delete;
    SonySshTunnel& operator=(const SonySshTunnel&) = delete;

    // 只取相机出示的公钥，不发送用户的任何凭据。随后的 open 只接受这一把密钥。
    CameraError probe(const QString& host, SonyHostKey* key, const std::atomic<bool>& abort);
    // 必须先 probe 过同一地址。登录被拒时返回 AccessAuthRequired，access->rejected 为真。
    CameraError open(const QString& host, const SonyLogin& login, const std::atomic<bool>& abort);
    void close();

    bool alive();
    QString socketPath() const;

    static bool fingerprintsMatch(const QString& expected, const QString& actual);

private:
    CameraError prepare();
    CameraError spawn(const QStringList& arguments);
    bool exited();
    void readOutput();
    bool waitsForPassword() const;
    QString knownHosts() const;

    const Options options_;
    std::unique_ptr<QTemporaryDir> directory_;
    QString program_;
    QString probedHost_;
    SonyHostKey hostKey_;
    pid_t child_ = -1;
    int terminal_ = -1;
    QByteArray output_;  // 只用来分辨失败原因，不记录
};

}  // namespace rawlab
