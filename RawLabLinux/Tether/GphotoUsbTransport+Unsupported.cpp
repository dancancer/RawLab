#include "GphotoUsbTransport.h"

namespace rawlab {
namespace {

CameraError unsupportedBuild() {
    return {CameraErrorCode::UnsupportedBuild, QStringLiteral("built without libgphoto2 headers"), {}};
}

}  // namespace

struct GphotoUsbTransport::Private {};

GphotoUsbTransport::GphotoUsbTransport(QByteArray) {}
GphotoUsbTransport::~GphotoUsbTransport() = default;
CameraError GphotoUsbTransport::enumerate(std::vector<CameraPort>*) { return unsupportedBuild(); }
CameraError GphotoUsbTransport::open(const CameraPort&, CaptureTarget, CameraInfo*, std::shared_ptr<const std::atomic<bool>>) { return unsupportedBuild(); }
void GphotoUsbTransport::close() {}
CameraError GphotoUsbTransport::listCard(std::vector<CardPhoto>*, const std::atomic<bool>&) { return unsupportedBuild(); }
CameraError GphotoUsbTransport::readCard(const CardPhoto&, quint64, char*, size_t) { return unsupportedBuild(); }
CameraError GphotoUsbTransport::download(const CapturedPhoto&, const ByteSink&, const Progress&, const std::atomic<bool>&) { return unsupportedBuild(); }
CameraError GphotoUsbTransport::cardPreview(const CardPhoto&, bool, QByteArray*, const std::atomic<bool>&) { return unsupportedBuild(); }
CameraError GphotoUsbTransport::pressShutter() { return unsupportedBuild(); }
CameraError GphotoUsbTransport::nextCapture(int, std::optional<CapturedPhoto>*) { return unsupportedBuild(); }
CameraError GphotoUsbTransport::previewFrame(QByteArray*) { return unsupportedBuild(); }
void GphotoUsbTransport::stopPreview() {}

}  // namespace rawlab
