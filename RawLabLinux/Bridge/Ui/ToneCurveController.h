#pragma once

#include "ToneCurveInteraction.h"

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <functional>
#include <vector>

namespace rawlab {

class DevelopController;

// 曲线面板界面状态与原子事务桥接控制器（挂在 DevelopController::curveUi 下）。
class ToneCurveController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by DevelopController")

    Q_PROPERTY(int activeTab READ activeTab NOTIFY uiStateChanged)
    Q_PROPERTY(bool isParametric READ isParametric NOTIFY uiStateChanged)
    Q_PROPERTY(int activeChannel READ activeChannel NOTIFY uiStateChanged)
    Q_PROPERTY(int selectedPoint READ selectedPoint NOTIFY uiStateChanged)
    Q_PROPERTY(int selectedSplit READ selectedSplit NOTIFY uiStateChanged)
    Q_PROPERTY(bool hasHover READ hasHover NOTIFY hoverChanged)
    Q_PROPERTY(double hoverX READ hoverX NOTIFY hoverChanged)
    Q_PROPERTY(int activeBand READ activeBand NOTIFY hoverChanged)

    Q_PROPERTY(bool anyCurveModified READ anyCurveModified NOTIFY curveStateChanged)
    Q_PROPERTY(bool activeTabModified READ activeTabModified NOTIFY curveStateChanged)
    Q_PROPERTY(bool canResetParametricBands READ canResetParametricBands NOTIFY curveStateChanged)
    Q_PROPERTY(bool canResetParametricSplits READ canResetParametricSplits NOTIFY curveStateChanged)
    Q_PROPERTY(int pointPreset READ pointPreset NOTIFY curveStateChanged)

    Q_PROPERTY(bool canEditCoordinates READ canEditCoordinates NOTIFY coordinateStateChanged)
    Q_PROPERTY(int selectedInputByte READ selectedInputByte NOTIFY coordinateStateChanged)
    Q_PROPERTY(int selectedOutputByte READ selectedOutputByte NOTIFY coordinateStateChanged)
    Q_PROPERTY(int defaultInputByte READ defaultInputByte NOTIFY coordinateStateChanged)
    Q_PROPERTY(int defaultOutputByte READ defaultOutputByte NOTIFY coordinateStateChanged)
    Q_PROPERTY(QString hoverInputText READ hoverInputText NOTIFY hoverChanged)
    Q_PROPERTY(QString hoverOutputText READ hoverOutputText NOTIFY hoverChanged)

    Q_PROPERTY(QString parametricReadoutLabel READ parametricReadoutLabel NOTIFY readoutChanged)
    Q_PROPERTY(QString parametricReadoutValue READ parametricReadoutValue NOTIFY readoutChanged)
    Q_PROPERTY(bool parametricReadoutActive READ parametricReadoutActive NOTIFY readoutChanged)
    Q_PROPERTY(bool parametricReadoutAccent READ parametricReadoutAccent NOTIFY readoutChanged)

    Q_PROPERTY(QString canvasAccessibleName READ canvasAccessibleName NOTIFY curveStateChanged)
    Q_PROPERTY(QString canvasAccessibleDescription READ canvasAccessibleDescription NOTIFY curveStateChanged)
    Q_PROPERTY(QString canvasTooltipText READ canvasTooltipText NOTIFY uiStateChanged)

public:
    explicit ToneCurveController(DevelopController* owner);

    int activeTab() const noexcept { return static_cast<int>(activeTab_); }
    bool isParametric() const noexcept { return isParametricTab(activeTab_); }
    int activeChannel() const noexcept { return static_cast<int>(tabToChannel(activeTab_)); }
    int selectedPoint() const noexcept { return effectiveSelectedPoint(); }
    int selectedSplit() const noexcept { return selectedSplit_; }
    bool hasHover() const noexcept { return hasHover_; }
    double hoverX() const noexcept { return hoverX_; }
    int activeBand() const noexcept { return activeBand_; }

    bool anyCurveModified() const noexcept;
    bool activeTabModified() const noexcept { return isTabModified(activeTab()); }
    bool canResetParametricBands() const noexcept;
    bool canResetParametricSplits() const noexcept;
    int pointPreset() const noexcept;

    bool canEditCoordinates() const noexcept;
    int selectedInputByte() const noexcept;
    int selectedOutputByte() const noexcept;
    int defaultInputByte() const noexcept;
    int defaultOutputByte() const noexcept;
    QString hoverInputText() const;
    QString hoverOutputText() const;

    QString parametricReadoutLabel() const;
    QString parametricReadoutValue() const;
    bool parametricReadoutActive() const noexcept;
    bool parametricReadoutAccent() const noexcept;

    QString canvasAccessibleName() const;
    QString canvasAccessibleDescription() const;
    QString canvasTooltipText() const;

    Q_INVOKABLE bool isTabModified(int tab) const noexcept;
    Q_INVOKABLE QString tabTitle(int tab) const;
    Q_INVOKABLE QString tabAccessibleStatus(int tab) const;
    Q_INVOKABLE void selectTab(int tab);
    Q_INVOKABLE void applyPointPreset(int preset);
    Q_INVOKABLE void resetActiveTab();
    Q_INVOKABLE void resetAllCurves();
    Q_INVOKABLE void resetParametricBands();
    Q_INVOKABLE void resetParametricSplits();
    Q_INVOKABLE void setSelectedInputByte(int value);
    Q_INVOKABLE void setSelectedOutputByte(int value);
    Q_INVOKABLE bool deletePointAt(int index);
    Q_INVOKABLE bool cancelActiveDrag();

    // 供 ToneCurveCanvasItem 直接调用的同步接口。
    bool canMutate() const noexcept;
    double effectiveLegacyPercentForActiveTab() const noexcept;
    bool hasActiveLegacySCurveOnRgb() const noexcept;
    ToneCurveShape activeShape() const;
    ToneCurveParametricState parametricState() const noexcept;
    const std::vector<ToneCurvePoint>& cachedActiveDisplayCurve() const;

    void setSelectedPointFromCanvas(int index);
    void setSelectedSplitFromCanvas(int split);
    void setHoverXFromCanvas(std::optional<double> normX);
    void setActiveBandFromCanvas(int band);
    bool stepKeyboardSelection(int delta);

    bool beginCanvasTransaction(const QString& labelKey);
    void clearLegacyInTransaction();
    void applyPointShapeInTransaction(const ToneCurveShape& nextShape, bool interactive);
    void applyParametricInTransaction(const ToneCurveParametricState& nextParam, bool interactive);
    void endCanvasTransaction();
    void cancelCanvasTransaction();

    void setDragCanceller(std::function<bool()> canceller) { dragCanceller_ = std::move(canceller); }

signals:
    void uiStateChanged();
    void hoverChanged();
    void curveStateChanged();
    void coordinateStateChanged();
    void readoutChanged();

private:
    int effectiveSelectedPoint() const noexcept;
    void onPhotoSwitched();
    void onAdjustmentsUpdated();
    void invalidateSampleCache() noexcept { sampleCacheValid_ = false; }

    DevelopController* owner_ = nullptr;
    ToneCurveTab activeTab_ = ToneCurveTab::PointRgb;
    int selectedPoint_ = -1;
    int selectedSplit_ = -1;
    bool hasHover_ = false;
    double hoverX_ = 0.0;
    int activeBand_ = -1;
    uint64_t generationBeforeDrag_ = 0u;
    std::function<bool()> dragCanceller_;

    mutable bool sampleCacheValid_ = false;
    mutable std::vector<ToneCurvePoint> sampleCache_;
};

}  // namespace rawlab
