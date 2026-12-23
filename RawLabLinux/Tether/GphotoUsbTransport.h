#pragma once

#include "CameraTransport.h"

#include <QByteArray>

#include <memory>

namespace rawlab {

// 经系统 libgphoto2（LGPL-2.1，运行时动态加载）访问 USB 相机。
// 构建时缺少头文件则编译为只会返回 UnsupportedBuild 的版本。
class GphotoUsbTransport final : public CameraTransport {
public:
    explicit GphotoUsbTransport(QByteArray soname = QByteArrayLiteral("libgphoto2.so.6"));
    ~GphotoUsbTransport() override;

    CameraError enumerate(std::vector<CameraPort>* ports) override;
    CameraError open(const CameraPort& port, CaptureTarget target, CameraInfo* info,
                     std::shared_ptr<const std::atomic<bool>> abort) override;
    void close() override;
    CameraError listCard(std::vector<CardPhoto>* photos, const std::atomic<bool>& cancel) override;
    CameraError readCard(const CardPhoto& photo, quint64 offset, char* buffer, size_t size) override;
    CameraError download(const CapturedPhoto& photo, const ByteSink& sink, const Progress& progress,
                         const std::atomic<bool>& abort) override;
    CameraError cardPreview(const CardPhoto& photo, bool large, QByteArray* jpeg, const std::atomic<bool>& abort) override;
    CameraError pressShutter() override;
    CameraError nextCapture(int timeoutMs, std::optional<CapturedPhoto>* photo) override;
    CameraError previewFrame(QByteArray* jpeg) override;
    void stopPreview() override;

private:
    struct Private;
    std::unique_ptr<Private> d;
};

}  // namespace rawlab
