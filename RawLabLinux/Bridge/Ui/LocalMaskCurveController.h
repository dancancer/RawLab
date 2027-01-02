#pragma once

#include "ToneCurveInteraction.h"

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace rawlab {

class DevelopController;
class LocalToolsController;

// 局部蒙版图层的白色点曲线状态与事务桥接（与 ToneCurveController 共享坐标栏与右键菜单契约）。
class LocalMaskCurveController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by LocalToolsController")

    Q_PROPERTY(int selectedPoint READ selectedPoint NOTIFY uiStateChanged)
    Q_PROPERTY(bool hasHover READ hasHover NOTIFY hoverChanged)
    Q_PROPERTY(double hoverX READ hoverX NOTIFY hoverChanged)

    Q_PROPERTY(bool activeTabModified READ isModified NOTIFY curveStateChanged)
    Q_PROPERTY(bool anyCurveModified READ isModified NOTIFY curveStateChanged)

    Q_PROPERTY(bool canEditCoordinates READ canEditCoordinates NOTIFY coordinateStateChanged)
    Q_PROPERTY(int selectedInputByte READ selectedInputByte NOTIFY coordinateStateChanged)
    Q_PROPERTY(int selectedOutputByte READ selectedOutputByte NOTIFY coordinateStateChanged)
    Q_PROPERTY(int defaultInputByte READ defaultInputByte NOTIFY coordinateStateChanged)
    Q_PROPERTY(int defaultOutputByte READ defaultOutputByte NOTIFY coordinateStateChanged)
    Q_PROPERTY(QString hoverInputText READ hoverInputText NOTIFY hoverChanged)
    Q_PROPERTY(QString hoverOutputText READ hoverOutputText NOTIFY hoverChanged)

    Q_PROPERTY(QString canvasAccessibleName READ canvasAccessibleName CONSTANT)
    Q_PROPERTY(QString canvasAccessibleDescription READ canvasAccessibleDescription NOTIFY curveStateChanged)
    Q_PROPERTY(QString canvasTooltipText READ canvasTooltipText CONSTANT)

public:
    LocalMaskCurveController(DevelopController* dev, LocalToolsController* tools);

    int selectedPoint() const noexcept { return effectiveSelectedPoint(); }
    bool hasHover() const noexcept { return hasHover_; }
    double hoverX() const noexcept { return hoverX_; }
    bool isModified() const noexcept;

    bool canEditCoordinates() const noexcept;
    int selectedInputByte() const noexcept;
    int selectedOutputByte() const noexcept;
    int defaultInputByte() const noexcept;
    int defaultOutputByte() const noexcept;
    QString hoverInputText() const;
    QString hoverOutputText() const;

    QString canvasAccessibleName() const;
    QString canvasAccessibleDescription() const;
    QString canvasTooltipText() const;

    Q_INVOKABLE void resetActiveTab();
    Q_INVOKABLE void resetAllCurves() { resetActiveTab(); }
    Q_INVOKABLE void setSelectedInputByte(int value);
    Q_INVOKABLE void setSelectedOutputByte(int value);
    Q_INVOKABLE bool deletePointAt(int index);
    Q_INVOKABLE bool cancelActiveDrag();

    bool canMutate() const noexcept;
    QString currentScopeKey() const;
    ToneCurveShape activeShape() const;
    const std::vector<ToneCurvePoint>& cachedDisplayCurve() const;

    void setSelectedPointFromCanvas(int index);
    void setHoverXFromCanvas(std::optional<double> normX);
    bool stepKeyboardSelection(int delta);

    bool beginCanvasTransaction();
    void applyPointShapeInTransaction(const ToneCurveShape& nextShape, bool interactive);
    void endCanvasTransaction();
    void cancelCanvasTransaction();

    void setDragCanceller(std::function<bool()> canceller) { dragCanceller_ = std::move(canceller); }
    void onLayerOrPhotoChanged();

signals:
    void uiStateChanged();
    void hoverChanged();
    void curveStateChanged();
    void coordinateStateChanged();

private:
    int effectiveSelectedPoint() const noexcept;
    void onMasksUpdated();
    void invalidateSampleCache() noexcept { sampleCacheValid_ = false; }

    DevelopController* dev_ = nullptr;
    LocalToolsController* tools_ = nullptr;
    std::string activeLayerId_;
    int selectedPoint_ = -1;
    bool hasHover_ = false;
    double hoverX_ = 0.0;
    uint64_t generationBeforeDrag_ = 0u;
    std::function<bool()> dragCanceller_;

    mutable bool sampleCacheValid_ = false;
    mutable std::vector<ToneCurvePoint> sampleCache_;
};

}  // namespace rawlab
