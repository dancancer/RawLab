#include "CameraTetherSession.h"

#include <QBuffer>
#include <QImageReader>

#include <utility>

namespace rawlab {
namespace {

constexpr int kThumbnailEdge = 320;
constexpr int kPreviewEdge = 1920;
constexpr std::chrono::milliseconds kProgressInterval{100};

// 在工作线程解码并缩小，UI 线程只负责显示。相机给的数据不可信，只接受 JPEG。
QImage decodePreview(const QByteArray& jpeg, int maxEdge) {
    QBuffer buffer;
    buffer.setData(jpeg);
    if (!buffer.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&buffer, "JPEG");
    reader.setAutoTransform(true);
    const QSize size = reader.size();
    if (!size.isValid()) return {};
    if (qMax(size.width(), size.height()) > maxEdge) reader.setScaledSize(size.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio));
    return reader.read();
}

}  // namespace

void CameraTetherSession::setWantedThumbnails(const QVector<CardPhoto>& photos) {
    std::lock_guard<std::mutex> lock(mutex_);
    wantedThumbnails_.assign(photos.begin(), photos.end());
}

void CameraTetherSession::requestPreview(const CardPhoto& photo) {
    std::lock_guard<std::mutex> lock(mutex_);
    wantedPreview_ = photo;
}

bool CameraTetherSession::previewsWanted() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return wantedPreview_.has_value() || !wantedThumbnails_.empty();
}

void CameraTetherSession::fetchWantedPreview() {
    std::optional<CardPhoto> photo;
    bool large = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (wantedPreview_) {
            photo = std::exchange(wantedPreview_, std::nullopt);
            large = true;
        } else if (!wantedThumbnails_.empty()) {
            photo = std::move(wantedThumbnails_.front());
            wantedThumbnails_.pop_front();
        }
    }
    if (!photo) return;
    QByteArray jpeg;
    const CameraError error = transport_->cardPreview(*photo, large, &jpeg, *abandon_);
    if (error.code == CameraErrorCode::Cancelled || leaveIfLost(error)) return;
    const QImage image = error ? QImage() : decodePreview(jpeg, large ? kPreviewEdge : kThumbnailEdge);
    if (large) emit previewReady(*photo, image);
    else emit thumbnailReady(*photo, image);
}

void CameraTetherSession::reportImportProgress(quint64 received) {
    status_.importBytes = received;
    const auto now = std::chrono::steady_clock::now();
    if (now < nextProgressAt_) return;
    nextProgressAt_ = now + kProgressInterval;
    publish();
}

}  // namespace rawlab
