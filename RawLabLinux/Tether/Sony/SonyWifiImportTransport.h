#pragma once

#include "../CameraTransport.h"
#include "SonyAccessStore.h"
#include "SonyPtpipConnection.h"
#include "SonySshTunnel.h"

#include <memory>
#include <optional>
#include <vector>

namespace rawlab {

// 经 Wi-Fi 从 Sony 相机挑选并导入原件。CameraPort::path 是相机的 IPv4 地址，只接受局域网地址。
// 只读：没有遥控快门和实时取景。中途放弃一张照片或协议出错后自动重连，会话看不到这个过程。
class SonyWifiImportTransport final : public CameraTransport {
public:
    struct Options {
        QString clientIdFile;  // 相机靠它认出配对过的 RawLab，必须长期不变
        quint16 port = 15740;
        bool allowLoopback = false;  // 只给测试用
        QString routeTable = QStringLiteral("/proc/net/route");
        SonyPtpipConnection::Timing timing;
        SonySshTunnel::Options ssh;
    };

    SonyWifiImportTransport(Options options, std::shared_ptr<SonyAccessStore> access);
    ~SonyWifiImportTransport() override;

    // 不扫描网络，只给出当前网络里相机最可能的地址：相机作热点时就是网关。
    CameraError enumerate(std::vector<CameraPort>* ports) override;
    CameraError open(const CameraPort& port, CaptureTarget target, CameraInfo* info,
                     std::shared_ptr<const std::atomic<bool>> abort) override;
    void close() override;
    CameraError listCard(std::vector<CardPhoto>* photos, const std::atomic<bool>& cancel) override;
    CameraError readCard(const CardPhoto& photo, quint64 offset, char* buffer, size_t size) override;
    CameraError download(const CapturedPhoto& photo, const ByteSink& sink, const Progress& progress,
                         const std::atomic<bool>& abort) override;
    bool canAbandonDownload() const override { return true; }
    CameraError cardPreview(const CardPhoto& photo, bool large, QByteArray* jpeg, const std::atomic<bool>& abort) override;
    CameraError pressShutter() override;
    CameraError nextCapture(int timeoutMs, std::optional<CapturedPhoto>* photo) override;
    CameraError previewFrame(QByteArray* jpeg) override;
    void stopPreview() override {}

private:
    CameraError openDirect(CameraInfo* info);
    CameraError openThroughSsh(const SonyLogin& login, CameraInfo* info);
    CameraError dial(const QString& socketPath, CameraInfo* info);
    CameraError askToConfirm(const SonyHostKey& key, const QVector<SonyLogin>& known) const;
    CameraError ensureConnected();
    CameraError find(const CardPhoto& photo, SonyAsset* asset, const std::atomic<bool>& cancel);
    SonyPtpipConnection::ClientId clientId();

    const Options options_;
    const std::shared_ptr<SonyAccessStore> access_;
    SonySshTunnel tunnel_;
    std::unique_ptr<SonyPtpipConnection> connection_;
    QString host_;
    std::optional<SonyLogin> login_;  // 本次连接使用的登录；为空表示直连
    std::shared_ptr<const std::atomic<bool>> abort_;
    QString serial_;
    std::vector<SonyAsset> listing_;  // 当前连接列出的照片
    bool listed_ = false;
    int previewFailures_ = 0;
};

// 从内核路由表（/proc/net/route 的内容）里找出可能是相机的地址，无线网卡在前。
QStringList sonyCameraHostCandidates(const QByteArray& routeTable, const std::function<bool(const QString&)>& isWireless);

}  // namespace rawlab
