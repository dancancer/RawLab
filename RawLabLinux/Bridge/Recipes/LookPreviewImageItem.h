#pragma once

#include "LookPreviewController.h"

#include <QImage>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QString>
#include <QtQml/qqmlregistration.h>

namespace rawlab {

// 用于在外观和大师配方卡片内显示 4:3 居中裁切实时小图的轻量画布控件，
// 直接承接内存中的 QImage，避免 URL 刷新闪烁并保持出图前后版面不跳动。
class LookPreviewImageItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(rawlab::LookPreviewController* controller READ controller WRITE setController NOTIFY bindingChanged)
    Q_PROPERTY(QString domain READ domain WRITE setDomain NOTIFY bindingChanged)
    Q_PROPERTY(QString itemId READ itemId WRITE setItemId NOTIFY bindingChanged)
    Q_PROPERTY(qreal cornerRadius READ cornerRadius WRITE setCornerRadius NOTIFY bindingChanged)
    Q_PROPERTY(bool hasPreview READ hasPreview NOTIFY hasPreviewChanged)

public:
    explicit LookPreviewImageItem(QQuickItem* parent = nullptr);
    ~LookPreviewImageItem() override = default;

    LookPreviewController* controller() const noexcept { return controller_; }
    void setController(LookPreviewController* controller);

    QString domain() const { return domainText_; }
    void setDomain(const QString& domain);

    QString itemId() const { return itemId_; }
    void setItemId(const QString& itemId);

    qreal cornerRadius() const noexcept { return cornerRadius_; }
    void setCornerRadius(qreal radius);

    bool hasPreview() const noexcept { return !image_.isNull(); }

    void paint(QPainter* painter) override;

signals:
    void bindingChanged();
    void hasPreviewChanged();

private:
    void refreshImage();

    QPointer<LookPreviewController> controller_;
    QString domainText_;
    LookPreviewDomain domainEnum_ = LookPreviewDomain::BundledLook;
    QString itemId_;
    qreal cornerRadius_ = 0.0;
    QImage image_;
};

}  // namespace rawlab
