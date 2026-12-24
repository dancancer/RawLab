#pragma once

#include "../CameraTypes.h"

#include <QByteArray>
#include <QString>

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <vector>

struct sony2fuji_sony_session;

namespace rawlab {

// 相机列表里的一张照片。location 只在本次连接内有效，重新连接后要按其余字段重新找。
struct SonyAsset {
    quint32 content = 0;
    quint32 file = 0;
    quint32 slot = 1;
    QString name;
    quint64 size = 0;
    qint64 modifiedEpochSec = 0;
};

// 一次 Sony PTP/IP 连接：命令和事件两条字节通道，协议全部交给 lutools 的会话机，这里只管收发。
// 所有读写都有时限，并能被 abort 随时打断。协议出错后会话机不能继续使用，alive() 变为 false，只能新建一个。
class SonyPtpipConnection {
public:
    struct Endpoint {
        QString host;
        quint16 port = 15740;
        QString socketPath;  // 非空时改连这个本机套接字，由 SSH 隧道转给相机
    };
    struct Timing {
        std::chrono::milliseconds connect{10000};
        std::chrono::milliseconds stall{15000};  // 每 64 KiB 必须在这段时间内收到
    };
    using ClientId = std::array<uint8_t, 16>;
    using BytesHandler = std::function<void(const char* data, size_t size)>;
    using Progress = std::function<void(quint64 received)>;

    SonyPtpipConnection(Endpoint endpoint, const ClientId& client, Timing timing, std::shared_ptr<const std::atomic<bool>> abort);
    ~SonyPtpipConnection();
    SonyPtpipConnection(const SonyPtpipConnection&) = delete;
    SonyPtpipConnection& operator=(const SonyPtpipConnection&) = delete;

    CameraError open(CameraInfo* info);
    // 让相机退出“浏览卡内照片”的状态后再断开。相机没有反应时最多等 timeout。
    void finish(std::chrono::milliseconds timeout);
    bool alive() const noexcept { return alive_; }

    CameraError list(std::vector<SonyAsset>* assets, const std::atomic<bool>& cancel);
    CameraError preview(const SonyAsset& asset, bool large, QByteArray* jpeg, const std::atomic<bool>& cancel);
    // 整张收完并核对大小和文件头之后，才一次性交给 handler。
    CameraError download(const SonyAsset& asset, const BytesHandler& handler, const Progress& progress,
                         const std::atomic<bool>& cancel);
    // 空闲时调用：处理相机事件，按需发保活。最多等 timeoutMs。
    CameraError idle(int timeoutMs);

private:
    struct Socket {
        ~Socket() { reset(); }
        void reset();
        int fd = -1;
    };

    CameraError connect(Socket* socket);
    CameraError drive(const std::atomic<bool>* cancel, const Progress* progress);
    CameraError begin(int status, const std::atomic<bool>* cancel, const Progress* progress = nullptr);
    CameraError sessionError();
    CameraError fail(CameraErrorCode code, const QString& detail);
    // 等到 fd 可用。返回空错误表示可用；超时、取消和断线各有错误码。
    CameraError waitFor(int fd, short events, std::chrono::steady_clock::time_point deadline, const std::atomic<bool>* cancel);
    CameraError send(Socket& socket, const char* data, size_t size, const std::atomic<bool>* cancel);
    CameraError receive(Socket& socket, size_t size, std::vector<uint8_t>* bytes, const std::atomic<bool>* cancel);

    const Endpoint endpoint_;
    Timing timing_;
    std::shared_ptr<const std::atomic<bool>> abort_;
    sony2fuji_sony_session* session_ = nullptr;
    Socket command_;
    Socket event_;
    std::chrono::steady_clock::time_point lastCommandAt_{};
    bool alive_ = false;
};

}  // namespace rawlab
