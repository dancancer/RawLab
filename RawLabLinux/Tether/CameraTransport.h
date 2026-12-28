#pragma once

#include "CameraTypes.h"

#include <QByteArray>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace rawlab {

// 与一台相机通信的最小接口。除构造外，所有调用（包括析构）都发生在联机会话的专用线程上，
// 实现不需要加锁。接口刻意没有删除操作：RawLab 从不改动存储卡里的文件。
class CameraTransport {
public:
    // 按顺序交付文件内容。中途失败时可能已经交付了一部分。
    using ByteSink = std::function<void(const char* data, size_t size)>;
    // 只给要整张收完才交给 ByteSink 的实现用：报告当前这张已收到的字节数。
    using Progress = std::function<void(quint64 received)>;

    virtual ~CameraTransport() = default;

    virtual CameraError enumerate(std::vector<CameraPort>* ports) = 0;
    // abort 置位后尽快返回 Cancelled；不能中断的实现可以忽略它。它在整个连接期间都有效，
    // 自动重连也要看它，所以由实现共同持有。
    virtual CameraError open(const CameraPort& port, CaptureTarget target, CameraInfo* info,
                             std::shared_ptr<const std::atomic<bool>> abort) = 0;
    virtual void close() = 0;

    // 只列 RawLab 能打开的照片。cancel 置位后尽快返回 Cancelled。
    virtual CameraError listCard(std::vector<CardPhoto>* photos, const std::atomic<bool>& cancel) = 0;
    // 恰好读满 size 字节才算成功；不支持分段读取的相机返回 NotSupported。
    virtual CameraError readCard(const CardPhoto& photo, quint64 offset, char* buffer, size_t size) = 0;
    // abort 置位后尽快放弃。canAbandonDownload 为假时只在即将断开连接的场合使用，
    // 为真时用户取消导入也会用到，放弃后连接必须仍然可用。
    virtual CameraError download(const CapturedPhoto& photo, const ByteSink& sink, const Progress& progress,
                                 const std::atomic<bool>& abort) = 0;
    virtual bool canAbandonDownload() const { return false; }
    // 卡内照片的缩略图或较大的预览（JPEG），只用于浏览，绝不当作原件保存。没有时返回 NotSupported。
    virtual CameraError cardPreview(const CardPhoto& photo, bool large, QByteArray* jpeg, const std::atomic<bool>& abort) = 0;

    // 按一次快门就返回，照片随后由 nextCapture 交出。
    virtual CameraError pressShutter() = 0;
    // 最多等 timeoutMs 毫秒。photo 为空表示没有照片在排队，断开前据此判断是否取完。
    // 机身快门和 pressShutter 的照片都从这里出来。
    // MemoryCapture 必须在下一次 nextCapture 之前下载：libgphoto2 只缓存最近两张，更早的会被丢弃。
    virtual CameraError nextCapture(int timeoutMs, std::optional<CapturedPhoto>* photo) = 0;

    virtual CameraError previewFrame(QByteArray* jpeg) = 0;
    virtual void stopPreview() = 0;
};

}  // namespace rawlab
