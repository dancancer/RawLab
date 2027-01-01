#pragma once

#include "AiExportPreparer.h"
#include "AiTaskQueue.h"
#include "../GeometryOpticsTypes.h"

#include <QObject>
#include <QTimer>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <array>

namespace rawlab {

class DevelopController;

struct AiDenoiseServices {
    std::shared_ptr<AiDenoiseCore> core;
    std::optional<AiModelDescriptor> descriptor;
    QString overrideDirectory;
    AiModelDownloadOptions download{};
    int debounceMs = 600;

    static AiDenoiseServices production();
};

class AiDenoiseController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by DevelopController")

    Q_PROPERTY(Phase phase READ phase NOTIFY changed)
    Q_PROPERTY(bool working READ working NOTIFY changed)
    Q_PROPERTY(double progress READ progress NOTIFY changed)
    Q_PROPERTY(QString modelStatusText READ modelStatusText NOTIFY changed)
    Q_PROPERTY(QString photoStatusText READ photoStatusText NOTIFY changed)
    Q_PROPERTY(QString detailText READ detailText NOTIFY changed)
    Q_PROPERTY(bool failed READ failed NOTIFY changed)
    Q_PROPERTY(bool canInstall READ canInstall NOTIFY changed)
    Q_PROPERTY(QString installActionText READ installActionText NOTIFY changed)
    Q_PROPERTY(bool canRemove READ canRemove NOTIFY changed)
    Q_PROPERTY(QString removeConfirmText READ removeConfirmText NOTIFY changed)
    Q_PROPERTY(QString modelArchiveName READ modelArchiveName NOTIFY changed)
    Q_PROPERTY(QString modelUrl READ modelUrl NOTIFY changed)
    Q_PROPERTY(QVariantList licenses READ licenses NOTIFY changed)
    Q_PROPERTY(QUrl licenseDirectory READ licenseDirectory NOTIFY changed)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)
    Q_PROPERTY(QString selectedDevice READ selectedDevice NOTIFY changed)
    Q_PROPERTY(bool canSelectDevice READ canSelectDevice NOTIFY changed)

    Q_PROPERTY(bool supportsPhoto READ supportsPhoto NOTIFY changed)
    Q_PROPERTY(bool requested READ requested NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(bool applied READ applied NOTIFY changed)
    Q_PROPERTY(bool canStart READ canStart NOTIFY changed)
    Q_PROPERTY(bool canRetry READ canRetry NOTIFY changed)
    Q_PROPERTY(double strength READ strength NOTIFY changed)
    Q_PROPERTY(bool qualityMode READ qualityMode NOTIFY changed)
    Q_PROPERTY(bool blocksOutput READ blocksOutput NOTIFY changed)
    Q_PROPERTY(bool previewBlocked READ previewBlocked NOTIFY changed)

public:
    enum class Phase {
        Probing, UnavailableBuild, NoHardware, NoModel, Downloading, Verifying, Installing, Ready, Preparing, Failed
    };
    Q_ENUM(Phase)

    explicit AiDenoiseController(DevelopController* owner);
    ~AiDenoiseController() override;

    Phase phase() const noexcept { return static_cast<Phase>(state_.index()); }
    const AiDenoiseState& state() const noexcept { return state_; }
    bool working() const noexcept;
    double progress() const noexcept;  // 小于 0 表示没有可用的总量
    QString modelStatusText() const;
    QString photoStatusText() const;
    QString detailText() const;
    bool failed() const noexcept { return std::holds_alternative<AiFailed>(state_); }
    bool canInstall() const noexcept;
    QString installActionText() const;
    bool canRemove() const;
    QString removeConfirmText() const;
    QString modelArchiveName() const;
    QString modelUrl() const;
    QVariantList licenses() const;
    QUrl licenseDirectory() const;
    QVariantList devices() const;
    QString selectedDevice() const { return deviceId_; }
    std::optional<QString> knownSelectedDevice() const {
        return deviceKnown_ ? std::optional<QString>(deviceId_) : std::nullopt;
    }
    bool canSelectDevice() const noexcept;

    bool supportsPhoto() const noexcept;
    bool requested() const noexcept { return active() || manualRequest_; }
    bool active() const noexcept;
    bool applied() const noexcept { return active() && aiPhotoApplied(state_); }
    bool canStart() const;
    bool canRetry() const;
    double strength() const noexcept;
    bool qualityMode() const noexcept;
    bool blocksOutput() const noexcept { return requested() && !applied(); }
    bool previewBlocked() const noexcept { return active() && !applied(); }

    // 面板或管理窗口可见、或打开了已启用 AI 的照片时才检测，启动应用不碰显卡。
    Q_INVOKABLE void activate();
    Q_INVOKABLE void refreshDevices();
    Q_INVOKABLE void selectDevice(const QString& deviceId);
    Q_INVOKABLE void downloadModel();
    Q_INVOKABLE void importModel(const QUrl& archive);
    Q_INVOKABLE void cancelModelTask();
    Q_INVOKABLE void removeModel();

    Q_INVOKABLE void setEnabled(bool enabled);
    Q_INVOKABLE void setStrength(double value, bool interactive = false);
    Q_INVOKABLE void setQualityMode(bool quality);
    Q_INVOKABLE void retry();
    Q_INVOKABLE void cancelPrepare();

    // 每次安排预览前调用：按当前照片参数启动、重启或结束 AI 处理。返回 false 时不要渲染，
    // 因为照片要求 AI 而结果还没就绪，渲染出来会是另一种画面。
    bool syncForRender();
    void resetPhotoTask();
    void onRenderFailure(bool notReady, const QString& message);
    void setDataDir(const QString& dataDir);

    AiSessionConfig sessionConfig() const;
    std::shared_ptr<AiExportPreparer> makeExportPreparer() const;
    QString exportItemText(const AiDenoiseState& state) const;

    void setServices(AiDenoiseServices services);

signals:
    void changed();
    void deviceSelected();

private:
    // 决定 AI 结果能否复用的输入，与 Mac 的 AIWorkIdentity 对应。其余调整只复用结果，不重新处理。
    // 照片文件本身被替换时，由核心在渲染时报告未就绪来发现，界面线程不为此读磁盘。
    struct PhotoIdentity {
        QString path;
        QString deviceId;
        uint32_t processingVersion = 0u;
        uint32_t x3fMode = 0u;
        uint32_t wbMode = 0u;
        float temperature = 0.0f;
        float tint = 0.0f;
        std::optional<float> recipeTint;  // 相对相机/基础色调的偏移
        float recipeStrength = 0.0f;
        bool quality = false;
        LensCorrectionState lens{};

        bool operator==(const PhotoIdentity& o) const {
            return path == o.path && deviceId == o.deviceId && processingVersion == o.processingVersion &&
                   x3fMode == o.x3fMode && wbMode == o.wbMode && temperature == o.temperature && tint == o.tint &&
                   recipeTint == o.recipeTint && recipeStrength == o.recipeStrength &&
                   quality == o.quality && lens == o.lens;
        }
    };
    struct ModelSnapshot {
        std::optional<AiModelLocation> location;
        std::array<QString, 3> licenseTexts;
    };
    using CancelFlag = std::shared_ptr<std::atomic<bool>>;

    static ModelSnapshot readModel(const AiModelStore& store);
    void dispatch(const AiDenoiseEvent& event);
    void rebuildStore();
    void startProbe();
    void startInstall(const QString& archivePath);
    void finishInstall(const AiModelResult& result, ModelSnapshot snapshot, bool imported);
    void resumePhoto();
    QString text(const char* key) const;
    QString text(const char* key, const QStringList& values) const;
    QString phaseText(int preparePhase) const;
    QString availabilityText(const AiDenoiseState& state) const;
    QString errorText(const AiModelError& error, bool imported) const;

    PhotoIdentity currentIdentity() const;
    bool editable() const;
    QString photoBlockReason() const;
    void requestPhoto();
    void synchronize(int delayMs);
    void startPrepare();
    void finishPrepare(const CancelFlag& token, const AiPrepareResult& result);
    void stopPrepare();

    DevelopController* owner_;
    AiDenoiseServices services_;
    QString dataDir_;
    std::shared_ptr<AiModelStore> store_;
    AiDenoiseState state_ = AiProbing{};
    AiCapability capability_;
    ModelSnapshot model_;
    QString deviceId_;
    bool deviceKnown_ = false;
    bool probeRequested_ = false;
    uint64_t probeId_ = 0u;
    CancelFlag modelCancel_;
    bool lastInstallImported_ = false;

    QTimer debounce_;
    std::optional<PhotoIdentity> requestedIdentity_;
    std::optional<PhotoIdentity> notReadyIdentity_;
    bool manualRequest_ = false;
    CancelFlag prepareCancel_;

    std::unique_ptr<AiTaskQueue> queue_;
};

}  // namespace rawlab
