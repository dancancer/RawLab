#pragma once

#include "AdjustmentTransferBridge.h"
#include "BatchExportRunner.h"
#include "PresetStoreBridge.h"
#include "../../Workspace/WorkspaceFolderModel.h"

#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <functional>

namespace rawlab {

class DevelopController;

class WorkflowController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by DevelopController")

    // User Presets
    Q_PROPERTY(QVariantList userPresets READ userPresets NOTIFY presetsChanged)
    Q_PROPERTY(int presetCount READ presetCount NOTIFY presetsChanged)
    Q_PROPERTY(QString presetStatusMessage READ presetStatusMessage NOTIFY presetsChanged)

    // Adjustment Copy / Paste Clipboard
    Q_PROPERTY(bool hasClipboard READ hasClipboard NOTIFY transferChanged)
    Q_PROPERTY(QString clipboardSourceName READ clipboardSourceName NOTIFY transferChanged)
    Q_PROPERTY(QString clipboardSummary READ clipboardSummary NOTIFY transferChanged)
    Q_PROPERTY(QString transferStatusMessage READ transferStatusMessage NOTIFY transferChanged)

    // Library Filters & Multi-Selection & Active Photo Cull Metadata
    Q_PROPERTY(int filterMinRating READ filterMinRating NOTIFY filterChanged)
    Q_PROPERTY(int filterFlag READ filterFlag NOTIFY filterChanged)
    Q_PROPERTY(QString filterColor READ filterColor NOTIFY filterChanged)
    Q_PROPERTY(bool filterEditedOnly READ filterEditedOnly NOTIFY filterChanged)
    Q_PROPERTY(QString filterSearchQuery READ filterSearchQuery NOTIFY filterChanged)
    Q_PROPERTY(bool hasActiveFilter READ hasActiveFilter NOTIFY filterChanged)
    Q_PROPERTY(int totalFolderPhotoCount READ totalFolderPhotoCount NOTIFY filterChanged)
    Q_PROPERTY(int filteredFolderPhotoCount READ filteredFolderPhotoCount NOTIFY filterChanged)

    Q_PROPERTY(QStringList selectedPhotoPaths READ selectedPhotoPaths NOTIFY selectionChanged)
    Q_PROPERTY(int selectedPhotoCount READ selectedPhotoCount NOTIFY selectionChanged)

    Q_PROPERTY(int currentPhotoRating READ currentPhotoRating NOTIFY cullChanged)
    Q_PROPERTY(int currentPhotoPickFlag READ currentPhotoPickFlag NOTIFY cullChanged)
    Q_PROPERTY(QString currentPhotoColorLabel READ currentPhotoColorLabel NOTIFY cullChanged)
    Q_PROPERTY(bool marksWriteXmp READ marksWriteXmp NOTIFY marksWriteXmpChanged)

    // Batch Export Queue
    Q_PROPERTY(int batchTargetCount READ batchTargetCount NOTIFY batchTargetsChanged)
    Q_PROPERTY(bool batchExportRunning READ batchExportRunning NOTIFY batchExportChanged)
    Q_PROPERTY(int batchExportTotal READ batchExportTotal NOTIFY batchExportChanged)
    Q_PROPERTY(int batchExportCompleted READ batchExportCompleted NOTIFY batchExportChanged)
    Q_PROPERTY(int batchExportSucceeded READ batchExportSucceeded NOTIFY batchExportChanged)
    Q_PROPERTY(int batchExportFailed READ batchExportFailed NOTIFY batchExportChanged)
    Q_PROPERTY(int batchExportSkipped READ batchExportSkipped NOTIFY batchExportChanged)
    Q_PROPERTY(double batchExportProgress READ batchExportProgress NOTIFY batchExportChanged)
    Q_PROPERTY(QString batchExportStatusMessage READ batchExportStatusMessage NOTIFY batchExportChanged)
    Q_PROPERTY(QVariantList batchExportItems READ batchExportItems NOTIFY batchExportChanged)

public:
    explicit WorkflowController(DevelopController* owner);
    ~WorkflowController() override;

    // Lifecycle hooks invoked by DevelopController
    void setDataDir(const QString& dirPath);
    void onFolderChanged();
    void onPhotoChanged();
    void shutdown();

    // User Presets
    QVariantList userPresets() const;
    int presetCount() const noexcept { return presets_.size(); }
    QString presetStatusMessage() const { return presetStatusMessage_; }

    Q_INVOKABLE void reloadPresets();
    Q_INVOKABLE bool saveCurrentAsPreset(const QString& name, const QVariantMap& scopeMap, bool overwrite = false);
    Q_INVOKABLE bool renamePreset(const QString& id, const QString& newName);
    Q_INVOKABLE bool deletePreset(const QString& id, bool isCorrupt = false);
    Q_INVOKABLE bool applyPresetToCurrent(const QString& id);
    Q_INVOKABLE int applyPresetToSelection(const QString& id);
    Q_INVOKABLE bool presetNameExists(const QString& name) const;

    // Copy / Paste / Sync Adjustments
    bool hasClipboard() const noexcept { return hasClipboard_; }
    QString clipboardSourceName() const { return clipboardSourceName_; }
    QString clipboardSummary() const { return clipboardSummary_; }
    QString transferStatusMessage() const { return transferStatusMessage_; }

    Q_INVOKABLE QVariantMap defaultPresetScope() const { return TransferModuleScope::presetDefault().toVariantMap(); }
    Q_INVOKABLE QVariantMap allPresetModulesScope() const {
        TransferModuleScope s = TransferModuleScope::allSelected();
        s.localMasks = false;
        s.spotHeal = false;
        return s.toVariantMap();
    }
    Q_INVOKABLE QVariantMap defaultCopyScope() const { return TransferModuleScope::copyDefault().toVariantMap(); }
    Q_INVOKABLE QVariantMap allModulesScope() const { return TransferModuleScope::allSelected().toVariantMap(); }

    Q_INVOKABLE bool copyCurrentAdjustments(const QVariantMap& scopeMap);
    Q_INVOKABLE bool pasteToCurrentPhoto();
    Q_INVOKABLE int pasteToSelectedPhotos();
    Q_INVOKABLE int syncCurrentToSelectedPhotos(const QVariantMap& scopeMap);
    Q_INVOKABLE QString defaultTransferJsonPath() const;
    Q_INVOKABLE QUrl defaultTransferJsonFolderUrl() const;
    Q_INVOKABLE QUrl defaultTransferJsonUrl() const;
    Q_INVOKABLE bool exportTransferJsonToPath(const QString& filePath);
    Q_INVOKABLE bool exportTransferJsonToUrl(const QUrl& fileUrl);
    Q_INVOKABLE bool importTransferJsonFromPath(const QString& filePath);
    Q_INVOKABLE bool importTransferJsonFromUrl(const QUrl& fileUrl);

    // Library Filtering
    int filterMinRating() const noexcept;
    int filterFlag() const noexcept;
    QString filterColor() const;
    bool filterEditedOnly() const noexcept;
    QString filterSearchQuery() const;
    bool hasActiveFilter() const noexcept;
    int totalFolderPhotoCount() const noexcept;
    int filteredFolderPhotoCount() const noexcept;

    Q_INVOKABLE void setFilterMinRating(int rating);
    Q_INVOKABLE void setFilterFlag(int flagFilter);
    Q_INVOKABLE void setFilterColor(const QString& color);
    Q_INVOKABLE void setFilterEditedOnly(bool editedOnly);
    Q_INVOKABLE void setFilterSearchQuery(const QString& query);
    Q_INVOKABLE void clearFilters();

    // Multi-Selection
    QStringList selectedPhotoPaths() const;
    int selectedPhotoCount() const noexcept { return selectedCanonPaths_.size(); }

    Q_INVOKABLE bool isPhotoSelected(const QString& photoPath) const;
    Q_INVOKABLE bool isCanonicalPathSelected(const QString& canonicalPath) const noexcept {
        return selectedCanonPaths_.contains(canonicalPath);
    }
    Q_INVOKABLE void selectPhotoSingle(const QString& photoPath);
    Q_INVOKABLE void togglePhotoSelected(const QString& photoPath);
    Q_INVOKABLE void selectPhotoRangeTo(const QString& photoPath);
    Q_INVOKABLE void selectAllVisible();
    Q_INVOKABLE void clearSelection();

    // Star Rating, Pick/Reject Flag, Color Label（存在 PhotoMarkStore，照片旁的 .xmp 只在打开开关后写）
    int currentPhotoRating() const;
    int currentPhotoPickFlag() const;
    QString currentPhotoColorLabel() const;

    Q_INVOKABLE bool setRating(int rating, bool applyToSelection = false);
    Q_INVOKABLE bool togglePickFlag(bool applyToSelection = false);
    Q_INVOKABLE bool toggleRejectFlag(bool applyToSelection = false);
    Q_INVOKABLE bool clearPickFlag(bool applyToSelection = false);
    Q_INVOKABLE bool toggleColorLabel(const QString& color, bool applyToSelection = false);
    bool marksWriteXmp() const noexcept;
    Q_INVOKABLE void setMarksWriteXmp(bool enabled);

    // Batch Export Queue
    int batchTargetCount() const;
    bool batchExportRunning() const noexcept { return batchExportRunning_; }
    int batchExportTotal() const noexcept { return batchExportTotal_; }
    int batchExportCompleted() const noexcept { return batchExportCompleted_; }
    int batchExportSucceeded() const noexcept { return batchExportSucceeded_; }
    int batchExportFailed() const noexcept { return batchExportFailed_; }
    int batchExportSkipped() const noexcept { return batchExportSkipped_; }
    double batchExportProgress() const noexcept {
        return batchExportTotal_ > 0 ? static_cast<double>(batchExportCompleted_) / static_cast<double>(batchExportTotal_) : 0.0;
    }
    QString batchExportStatusMessage() const { return batchExportStatusMessage_; }
    QVariantList batchExportItems() const { return batchExportItems_; }

    Q_INVOKABLE QString defaultBatchOutputDir() const;
    Q_INVOKABLE QStringList batchTargetPaths() const;
    Q_INVOKABLE bool startBatchExport(
        const QString& outputDir,
        const QString& filenamePrefix,
        int conflictPolicy,
        int format,
        int colorSpace,
        int jpegQuality,
        int tiffCompression,
        int longEdge,
        int outputSharpening,
        bool includeLocation,
        bool includeSerials
    );
    Q_INVOKABLE void cancelBatchExport();
    bool waitForBatchExportFinished(int timeoutMs = 30000);
    bool waitForPendingBatchTransfer(int timeoutMs = 10000);

signals:
    void presetsChanged();
    void transferChanged();
    void filterChanged();
    void selectionChanged();
    void cullChanged();
    void marksWriteXmpChanged();
    void batchTargetsChanged();
    void batchExportChanged();
    void batchExportFinished(bool cancelled, int succeeded, int failed, int skipped);

private:
    const UserPresetEntry* findPresetById(const QString& id) const;
    bool applyTransferPayloadToActivePhoto(const QJsonObject& payload, const QString& historyLabel, QString* errorOut);
    int applyTransferPayloadToPaths(const QJsonObject& payload, const QStringList& targetPaths, const QString& historyLabel, QString* statusOut);
    int runBatchTransferWithPrecheck(const QJsonObject& payload, const QStringList& targetPaths, const QString& historyLabel, bool isPreset);
    struct PendingBatchExportRequest {
        QString cleanDir;
        QStringList targets;
        QString prefix;
        BatchExportConflictPolicy policy = BatchExportConflictPolicy::UniqueSuffix;
        ExportOptions::Format fmt = ExportOptions::Format::Jpeg;
        int colorSpace = 0;
        int jpegQuality = 92;
        int tiffCompression = 0;
        int longEdge = 0;
        int outputSharpening = 0;
        bool includeLocation = false;
        bool includeSerials = false;
    };
    void launchBatchExportAfterPrecheck(const PendingBatchExportRequest& req);
    void cancelBatchExportAfterPrecheck();
    void reportTransferNotice(const QString& message, bool isError);
    QStringList resolveCullTargets(bool applyToSelection) const;
    PhotoCullMetadata firstTargetMarks(const QStringList& targets) const;
    bool changeMarks(const QStringList& targets, const std::function<void(PhotoCullMetadata&)>& change);
    void reportMarkError(const QString& error);
    bool isActivePhotoVisibleInFilter() const;
    void applyFilterSpec(const LibraryFilterSpec& next);
    void handleBatchItemUpdate(const BatchExportItemUpdate& upd);
    void handleBatchFinished(bool cancelled, int succeeded, int failed, int skipped);

    DevelopController* owner_ = nullptr;
    PresetStoreBridge presetStore_;
    QVector<UserPresetEntry> presets_;
    QString presetStatusMessage_;

    bool hasClipboard_ = false;
    QJsonObject clipboardPayload_;
    QString clipboardSourceName_;
    QString clipboardSummary_;
    QString transferStatusMessage_;

    QString markError_;
    QSet<QString> selectedCanonPaths_;
    QString selectionAnchorPath_;

    BatchExportRunner batchRunner_;
    bool batchExportRunning_ = false;
    int batchExportTotal_ = 0;
    int batchExportCompleted_ = 0;
    int batchExportSucceeded_ = 0;
    int batchExportFailed_ = 0;
    int batchExportSkipped_ = 0;
    QString batchExportStatusMessage_;
    QVariantList batchExportItems_;
};

}  // namespace rawlab
