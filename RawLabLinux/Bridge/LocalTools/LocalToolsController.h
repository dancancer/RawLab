#pragma once

#include "LocalMaskTypes.h"
#include "SpotHealTypes.h"
#include "../DevelopWorker.h"

#include <QImage>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <memory>
#include <optional>

namespace rawlab {

class DevelopController;
class LocalMaskCurveController;
class ObjectMaskController;
class SubjectMaskController;
struct ObjectMaskOverlayJob;
struct ObjectMaskPhoto;
struct SubjectMaskPhoto;
struct SubjectMaskRequest;

class LocalToolsController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by DevelopController")
    Q_MOC_INCLUDE("Bridge/ObjectMask/ObjectMaskController.h")
    Q_MOC_INCLUDE("Bridge/SubjectMask/SubjectMaskController.h")
    Q_MOC_INCLUDE("Bridge/Ui/LocalMaskCurveController.h")

    Q_PROPERTY(int activeTool READ activeTool WRITE setActiveTool NOTIFY uiStateChanged)
    Q_PROPERTY(bool localMasksToolActive READ localMasksToolActive NOTIFY uiStateChanged)
    Q_PROPERTY(bool spotHealToolActive READ spotHealToolActive NOTIFY uiStateChanged)
    Q_PROPERTY(bool showMaskOverlay READ showMaskOverlay WRITE setShowMaskOverlay NOTIFY uiStateChanged)
    Q_PROPERTY(bool showMaskPins READ showMaskPins WRITE setShowMaskPins NOTIFY uiStateChanged)
    Q_PROPERTY(bool rangeEyedropperActive READ rangeEyedropperActive WRITE setRangeEyedropperActive NOTIFY uiStateChanged)
    Q_PROPERTY(int selectedLayerIndex READ selectedLayerIndex WRITE setSelectedLayerIndex NOTIFY uiStateChanged)
    Q_PROPERTY(int selectedComponentIndex READ selectedComponentIndex WRITE setSelectedComponentIndex NOTIFY uiStateChanged)
    Q_PROPERTY(int selectedSpotIndex READ selectedSpotIndex WRITE setSelectedSpotIndex NOTIFY uiStateChanged)

    Q_PROPERTY(double brushRadius READ brushRadius WRITE setBrushRadius NOTIFY uiStateChanged)
    Q_PROPERTY(double brushFeather READ brushFeather WRITE setBrushFeather NOTIFY uiStateChanged)
    Q_PROPERTY(double brushFlow READ brushFlow WRITE setBrushFlow NOTIFY uiStateChanged)
    Q_PROPERTY(double brushDensity READ brushDensity WRITE setBrushDensity NOTIFY uiStateChanged)
    Q_PROPERTY(bool brushAutoMask READ brushAutoMask WRITE setBrushAutoMask NOTIFY uiStateChanged)
    Q_PROPERTY(bool brushErase READ brushErase WRITE setBrushErase NOTIFY uiStateChanged)

    Q_PROPERTY(bool imageMaskBrushFull READ imageMaskBrushFull NOTIFY uiStateChanged)
    Q_PROPERTY(rawlab::SubjectMaskController* subject READ subject CONSTANT)
    Q_PROPERTY(rawlab::ObjectMaskController* object READ object CONSTANT)
    Q_PROPERTY(rawlab::LocalMaskCurveController* maskCurve READ maskCurve CONSTANT)

    Q_PROPERTY(int spotMode READ spotMode WRITE setSpotMode NOTIFY uiStateChanged)
    Q_PROPERTY(double spotRadius READ spotRadius WRITE setSpotRadius NOTIFY uiStateChanged)
    Q_PROPERTY(double spotFeather READ spotFeather WRITE setSpotFeather NOTIFY uiStateChanged)
    Q_PROPERTY(double spotOpacity READ spotOpacity WRITE setSpotOpacity NOTIFY uiStateChanged)

    Q_PROPERTY(QVariantList layers READ layers NOTIFY masksChanged)
    Q_PROPERTY(int layerCount READ layerCount NOTIFY masksChanged)
    Q_PROPERTY(QVariantMap selectedLayer READ selectedLayer NOTIFY masksChanged)
    Q_PROPERTY(QVariantMap selectedComponent READ selectedComponent NOTIFY masksChanged)
    Q_PROPERTY(bool localMasksModified READ localMasksModified NOTIFY masksChanged)
    Q_PROPERTY(bool canDuplicateLayer READ canDuplicateLayer NOTIFY layerActionsChanged)
    Q_PROPERTY(bool isolatingLayer READ isIsolatingLayer NOTIFY uiStateChanged)
    Q_PROPERTY(QString isolatedLayerId READ isolatedLayerIdQml NOTIFY uiStateChanged)
    Q_PROPERTY(int isolatedLayerIndex READ isolatedLayerIndex NOTIFY uiStateChanged)
    Q_PROPERTY(QString isolatedLayerName READ isolatedLayerName NOTIFY uiStateChanged)
    Q_PROPERTY(QString isolationBannerText READ isolationBannerText NOTIFY uiStateChanged)

    Q_PROPERTY(QVariantList spotItems READ spotItems NOTIFY spotHealChanged)
    Q_PROPERTY(int spotCount READ spotCount NOTIFY spotHealChanged)
    Q_PROPERTY(QVariantMap selectedSpot READ selectedSpot NOTIFY spotHealChanged)
    Q_PROPERTY(bool spotHealModified READ spotHealModified NOTIFY spotHealChanged)

    Q_PROPERTY(quint64 overlayRevision READ overlayRevision NOTIFY overlayImageChanged)
    Q_PROPERTY(QVariantMap lastRangeSample READ lastRangeSample NOTIFY rangeSampleReady)

public:
    enum ActiveTool : int {
        ToolNone = 0,
        ToolLocalMasks = 1,
        ToolSpotHeal = 2
    };
    Q_ENUM(ActiveTool)

    explicit LocalToolsController(DevelopController* owner);
    ~LocalToolsController() override;

    int activeTool() const noexcept { return activeTool_; }
    bool localMasksToolActive() const noexcept { return activeTool_ == ToolLocalMasks; }
    bool spotHealToolActive() const noexcept { return activeTool_ == ToolSpotHeal; }
    bool showMaskOverlay() const noexcept { return showMaskOverlay_; }
    bool showMaskPins() const noexcept { return showMaskPins_; }
    bool rangeEyedropperActive() const noexcept { return rangeEyedropperActive_; }
    int selectedLayerIndex() const noexcept { return selectedLayerIndex_; }
    int selectedComponentIndex() const noexcept { return selectedComponentIndex_; }
    int selectedSpotIndex() const noexcept { return selectedSpotIndex_; }

    double brushRadius() const noexcept { return brushRadius_; }
    double brushFeather() const noexcept { return brushFeather_; }
    double brushFlow() const noexcept { return brushFlow_; }
    double brushDensity() const noexcept { return brushDensity_; }
    bool brushAutoMask() const noexcept { return brushAutoMask_; }
    bool brushErase() const noexcept { return brushErase_; }
    // 选中的图像蒙版已经不能再画。
    bool imageMaskBrushFull() const;
    SubjectMaskController* subject();
    ObjectMaskController* object();
    LocalMaskCurveController* maskCurve() const noexcept { return maskCurve_.get(); }
    bool objectOpen() const noexcept;

    int spotMode() const noexcept { return spotMode_; }
    double spotRadius() const noexcept { return spotRadius_; }
    double spotFeather() const noexcept { return spotFeather_; }
    double spotOpacity() const noexcept { return spotOpacity_; }

    QVariantList layers() const;
    int layerCount() const noexcept;
    QVariantMap selectedLayer() const;
    QVariantMap selectedComponent() const;
    bool localMasksModified() const noexcept;
    bool canDuplicateLayer() const noexcept;
    bool isIsolatingLayer() const;
    QString isolatedLayerIdQml() const;
    int isolatedLayerIndex() const;
    QString isolatedLayerName() const;
    QString isolationBannerText() const;
    std::string activeIsolatedLayerId() const;
    // 仅供画布预览与 100% 清晰小块使用，不改动共享编辑状态。
    DarkroomState canvasPreviewState(const DarkroomState& source) const;
    LocalMaskStackState effectiveCanvasMasks() const;
    void connectOwnerSignals();

    QVariantList spotItems() const;
    int spotCount() const noexcept;
    QVariantMap selectedSpot() const;
    bool spotHealModified() const noexcept;

    quint64 overlayRevision() const noexcept { return overlayRevision_; }
    QVariantMap lastRangeSample() const { return lastRangeSample_; }

    const QImage& maskOverlayImage() const noexcept { return maskOverlayImage_; }
    uint64_t maskOverlayPhotoEpoch() const noexcept { return maskOverlayPhotoEpoch_; }
    uint64_t maskOverlayRequestedPhotoEpoch() const noexcept { return maskOverlayRequestedPhotoEpoch_; }
    const LocalMaskStackState& maskStack() const noexcept;
    const SpotHealStackState& spotStack() const noexcept;

    Q_INVOKABLE void setActiveTool(int tool);
    Q_INVOKABLE void toggleMasksTool();
    Q_INVOKABLE void toggleSpotHealTool();
    Q_INVOKABLE void deactivateTools();
    Q_INVOKABLE void setShowMaskOverlay(bool show);
    Q_INVOKABLE void toggleMaskOverlay();
    Q_INVOKABLE void setShowMaskPins(bool show);
    Q_INVOKABLE void setRangeEyedropperActive(bool active);
    Q_INVOKABLE void setSelectedLayerIndex(int index);
    Q_INVOKABLE void setSelectedComponentIndex(int index);
    Q_INVOKABLE void setSelectedSpotIndex(int index);

    Q_INVOKABLE void setBrushRadius(double radius);
    Q_INVOKABLE void setBrushFeather(double feather);
    Q_INVOKABLE void setBrushFlow(double flow);
    Q_INVOKABLE void setBrushDensity(double density);
    Q_INVOKABLE void setBrushAutoMask(bool enabled);
    Q_INVOKABLE void setBrushErase(bool erase);

    Q_INVOKABLE void setSpotMode(int mode);
    Q_INVOKABLE void setSpotRadius(double radius);
    Q_INVOKABLE void setSpotFeather(double feather);
    Q_INVOKABLE void setSpotOpacity(double opacity);

    Q_INVOKABLE int addLayerWithComponent(int kind);
    Q_INVOKABLE void activateComponentKind(int kind);
    Q_INVOKABLE int addComponentToSelectedLayer(int kind, int op = 0);
    Q_INVOKABLE int duplicateLayer(int layerIndex, bool invert = false);
    Q_INVOKABLE int duplicateSelectedLayer();
    Q_INVOKABLE void toggleIsolateLayer(int layerIndex);
    Q_INVOKABLE void exitMaskLayerIsolation(bool reschedule = true);
    Q_INVOKABLE void removeLayer(int layerIndex);
    Q_INVOKABLE void removeComponent(int layerIndex, int compIndex);
    Q_INVOKABLE void setLayerName(int layerIndex, const QString& name);
    Q_INVOKABLE void setLayerEnabled(int layerIndex, bool enabled);
    Q_INVOKABLE void setLayerInverted(int layerIndex, bool inverted);
    Q_INVOKABLE void setLayerAmount(int layerIndex, double amount, bool interactive = false);

    Q_INVOKABLE void setComponentEnabled(int layerIndex, int compIndex, bool enabled);
    Q_INVOKABLE void setComponentInverted(int layerIndex, int compIndex, bool inverted);
    Q_INVOKABLE void setComponentOp(int layerIndex, int compIndex, int op);
    Q_INVOKABLE void setComponentOpacity(int layerIndex, int compIndex, double opacity, bool interactive = false);

    Q_INVOKABLE void setLinearParams(int layerIndex, int compIndex, double startX, double startY,
        double endX, double endY, double feather, bool interactive = false);
    Q_INVOKABLE void setRadialParams(int layerIndex, int compIndex, double cx, double cy,
        double rx, double ry, double rotDeg, double feather, double midpoint, bool interactive = false);
    Q_INVOKABLE void setImageMaskFeather(int layerIndex, int compIndex, double feather, bool interactive = false);
    Q_INVOKABLE void beginBrushStroke(double srcX, double srcY);
    Q_INVOKABLE void appendBrushPoint(double srcX, double srcY);
    Q_INVOKABLE void endBrushStroke();
    Q_INVOKABLE void setLuminanceRange(int layerIndex, int compIndex, double low, double high,
        double lowFeather, double highFeather, bool interactive = false);
    Q_INVOKABLE void setColorRange(int layerIndex, int compIndex, double srcHue, double srcSat, double srcLum,
        double range, double hueRange, double satRange, double lumRange, bool interactive = false);
    Q_INVOKABLE void setLowSatProtect(int layerIndex, int compIndex, double threshold, double feather,
        double strength, bool interactive = false);
    Q_INVOKABLE void sampleRangeAtOutputNorm(double outX, double outY);

    Q_INVOKABLE void setLocalAdjustment(int layerIndex, const QString& field, double value, bool interactive = false);
    Q_INVOKABLE void setLocalToneCurveCustom(int layerIndex, bool custom);
    Q_INVOKABLE int insertLocalToneCurvePoint(int layerIndex, double x, double y, bool interactive = false);
    Q_INVOKABLE void moveLocalToneCurvePoint(int layerIndex, int ptIndex, double x, double y, bool interactive = false);
    Q_INVOKABLE void removeLocalToneCurvePoint(int layerIndex, int ptIndex);
    Q_INVOKABLE void resetLocalToneCurve(int layerIndex);
    Q_INVOKABLE QVariantList sampleLocalToneCurvePolyline(int layerIndex, int sampleCount = 129) const;
    Q_INVOKABLE void resetLayerAdjustments(int layerIndex);
    Q_INVOKABLE void clearAllLocalMasks();

    Q_INVOKABLE int addSpotCircle(double srcX, double srcY);
    Q_INVOKABLE void beginSpotStroke(double srcX, double srcY);
    Q_INVOKABLE void appendSpotStrokePoint(double srcX, double srcY);
    Q_INVOKABLE void endSpotStroke();
    Q_INVOKABLE void moveSpotTarget(int index, double srcX, double srcY, bool interactive = false);
    Q_INVOKABLE void moveSpotSource(int index, double srcX, double srcY, bool interactive = false);
    Q_INVOKABLE void setSpotItemMode(int index, int mode);
    Q_INVOKABLE void setSpotItemSourceMode(int index, int sourceMode);
    Q_INVOKABLE void setSpotItemEnabled(int index, bool enabled);
    Q_INVOKABLE void setSpotItemRadius(int index, double radius, bool interactive = false);
    Q_INVOKABLE void setSpotItemFeather(int index, double feather, bool interactive = false);
    Q_INVOKABLE void setSpotItemOpacity(int index, double opacity, bool interactive = false);
    Q_INVOKABLE void removeSpotItem(int index);
    Q_INVOKABLE void clearAllSpotHeal();

    void beginCanvasDrag();
    void finishCanvasDrag();
    void cancelCanvasDrag();

    Q_INVOKABLE void stepActiveToolRadius(bool increase);
    Q_INVOKABLE void stepActiveToolFeather(bool increase);
    Q_INVOKABLE bool handleEscape();

    // 供“选择主体”与“选择物体”使用。photo 在没有打开照片时为空；ready 表示没有在裁剪、对比、取色、导出或被 Agent 接管；
    // handsFree 表示没有按住鼠标，也没有调到一半的参数，这时写入才会自成一步撤销。
    std::optional<SubjectMaskPhoto> subjectPhoto() const;
    std::optional<ObjectMaskPhoto> objectPhoto() const;
    SubjectMaskRequest subjectRequest() const;
    bool subjectReady() const;
    bool subjectHandsFree() const;
    // 加成新图层、选中并立刻保存；图层或蒙版数据超过上限时返回 false，什么都不改。
    bool addSubjectLayer(
        const std::shared_ptr<const RasterMaskParams>& raster,
        const QString& layerNameKey = QStringLiteral("主体"),
        const QString& undoLabelKey = QStringLiteral("选择主体"),
        bool inverted = false
    );
    std::optional<ObjectMaskOverlayJob> buildObjectMaskOverlayJob(
        const std::shared_ptr<const RasterMaskParams>& raster,
        bool hasFineEdge,
        uint64_t overlayEpoch
    ) const;
    void cancelObjectSelect();
    void leaveObjectSelect();

    // Lifecycle hooks invoked by DevelopController
    void onPhotoReset();
    void onExternalStateReplaced();
    // 仅由 Undo / Redo 调用：如果恢复出了之前不存在的蒙版图层，自动选中它（外部与 Agent 编辑不抢选中）。
    void onHistoryStateReplaced(const std::vector<std::string>& previousLayerIds);
    void noteRenderScheduled();
    void scheduleRenderForMaskChange(bool interactive);
    void requestMaskOverlayRefresh(bool interactive = false);
    void clearMaskOverlayImage();
    void handleLocalMaskOverlayFrame(const std::shared_ptr<const LocalMaskOverlayFrame>& frame);
    void handleRangeSampleResult(const RangeSampleResult& sample);

signals:
    void uiStateChanged();
    void masksChanged();
    void layerActionsChanged();
    void spotHealChanged();
    void overlayImageChanged();
    void rangeSampleReady(const QVariantMap& sample);

private:
    friend class LocalMaskCurveController;
    // 正在图像蒙版上画的一笔，和落笔前的图层。
    struct ImageMaskStroke {
        LocalMaskLayerState layer;
        size_t usedPoints = 0u;
        BrushStrokeParams stroke;
        std::string newBrushId;
    };

    BrushStrokeParams newStroke(double srcX, double srcY) const;
    void beginImageMaskStroke(const std::string& imageComponentId, double srcX, double srcY);
    LocalMaskStackState& mutableMaskStack() noexcept;
    SpotHealStackState& mutableSpotStack() noexcept;
    void reconcileSelection();
    void finishInteractiveGesture(const QString& gestureKey, bool refreshOverlay);
    void commitMaskMutation(bool interactive, bool refreshOverlay);
    void commitSpotMutation(bool interactive);
    MaskComponentState makeDefaultComponent(MaskComponentKind kind, MaskBooleanOp op) const;
    bool ensureValidLayer(int layerIndex) const noexcept;
    bool ensureValidComponent(int layerIndex, int compIndex) const noexcept;
    bool ensureValidSpot(int index) const noexcept;

    DevelopController* owner_ = nullptr;
    int activeTool_ = ToolNone;
    bool showMaskOverlay_ = true;
    bool showMaskPins_ = true;
    bool rangeEyedropperActive_ = false;
    int selectedLayerIndex_ = -1;
    int selectedComponentIndex_ = -1;
    int selectedSpotIndex_ = -1;

    double brushRadius_ = 0.035;
    double brushFeather_ = 50.0;
    double brushFlow_ = 100.0;
    double brushDensity_ = 100.0;
    bool brushAutoMask_ = false;
    bool brushErase_ = false;
    bool brushStrokeActive_ = false;
    int brushStrokeLayer_ = -1;
    int brushStrokeComp_ = -1;
    int brushStrokeIdx_ = -1;
    std::optional<ImageMaskStroke> imageMaskStroke_;

    int spotMode_ = static_cast<int>(SpotHealMode::Heal);
    double spotRadius_ = 0.018;
    double spotFeather_ = 50.0;
    double spotOpacity_ = 100.0;
    bool spotStrokeActive_ = false;
    int spotStrokeItemIdx_ = -1;

    uint64_t generationBeforeDrag_ = 0u;
    int spotBeforeDrag_ = -1;

    LocalMaskStackState renderedMasks_;  // 最近一次提交渲染时的有效画布蒙版
    std::string isolatedLayerId_;        // “只看这一层”临时隔离的图层 ID（不持久化、不进撤销）
    std::string renderedIsolatedLayerId_;
    uint64_t localOverlayEpoch_ = 0u;
    uint64_t rangeSampleRequestId_ = 0u;
    std::string rangeSampleLayerId_;
    std::string rangeSampleCompId_;
    bool maskOverlayInteractivePending_ = false;
    QImage maskOverlayImage_;
    uint64_t maskOverlayPhotoEpoch_ = 0u;
    uint64_t maskOverlayRequestedPhotoEpoch_ = 0u;
    quint64 overlayRevision_ = 0u;
    QVariantMap lastRangeSample_;
    std::unique_ptr<SubjectMaskController> subject_;
    std::unique_ptr<ObjectMaskController> object_;
    std::unique_ptr<LocalMaskCurveController> maskCurve_;
};

}  // namespace rawlab
