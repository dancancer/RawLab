#pragma once

#include <QImage>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

namespace rawlab {

// 等比居中显示一张已经解码好的图：相机缩略图、大图预览和实时取景。缩放交给显卡，不在 UI 线程处理像素。
class CameraImageItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    // QML 里相机还没就绪时用 undefined 表示“没有图”。
    Q_PROPERTY(QImage image READ image WRITE setImage RESET clearImage NOTIFY imageChanged)
    Q_PROPERTY(bool hasImage READ hasImage NOTIFY imageChanged)

public:
    explicit CameraImageItem(QQuickItem* parent = nullptr);

    QImage image() const { return image_; }
    void setImage(const QImage& image);
    void clearImage() { setImage({}); }
    bool hasImage() const { return !image_.isNull(); }

signals:
    void imageChanged();

protected:
    QSGNode* updatePaintNode(QSGNode* node, UpdatePaintNodeData*) override;
    void geometryChange(const QRectF& next, const QRectF& previous) override;

private:
    QImage image_;
    bool textureStale_ = false;
};

}  // namespace rawlab
