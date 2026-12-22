#pragma once

#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

#include <array>
#include <cstdint>

namespace rawlab {

class HistogramItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool hasData READ hasData NOTIFY histogramChanged)
    Q_PROPERTY(bool shadowClipped READ shadowClipped NOTIFY histogramChanged)
    Q_PROPERTY(bool highlightClipped READ highlightClipped NOTIFY histogramChanged)
    Q_PROPERTY(quint32 shadowClipPixels READ shadowClipPixels NOTIFY histogramChanged)
    Q_PROPERTY(quint32 highlightClipPixels READ highlightClipPixels NOTIFY histogramChanged)

public:
    explicit HistogramItem(QQuickItem* parent = nullptr);

    bool hasData() const noexcept { return hasData_; }
    bool shadowClipped() const noexcept { return shadowClipPixels_ > 0u; }
    bool highlightClipped() const noexcept { return highlightClipPixels_ > 0u; }
    quint32 shadowClipPixels() const noexcept { return shadowClipPixels_; }
    quint32 highlightClipPixels() const noexcept { return highlightClipPixels_; }

    void setBins(
        const std::array<uint32_t, 768>& rgbBins,
        uint32_t shadowClip,
        uint32_t highlightClip,
        uint32_t totalPixels
    );
    void clearBins();

    void paint(QPainter* painter) override;

signals:
    void histogramChanged();

private:
    std::array<uint32_t, 768> rgbBins_{};
    uint32_t shadowClipPixels_ = 0u;
    uint32_t highlightClipPixels_ = 0u;
    uint32_t totalPixels_ = 0u;
    bool hasData_ = false;
};

}  // namespace rawlab
