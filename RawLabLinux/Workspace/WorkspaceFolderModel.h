#pragma once

#include "PhotoMarkStore.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>

#include <cstdint>
#include <memory>
#include <vector>

namespace rawlab {

class SharedEditStore;

struct WorkspacePhotoEntry {
    QString path;
    QString canonicalPath;
    QString name;
    uint64_t fileSize = 0u;
    int64_t mtimeNs = 0;
    bool isEdited = false;
    bool hasSidecar = false;
    int editRevision = 0;
    int rating = 0;
    int pickFlag = 0;
    QString colorLabel;
};

struct LibraryFilterSpec {
    int minRating = 0;      // 0..5
    int flagFilter = 0;     // 0 = All, 1 = Picked, -1 = Rejected, 2 = Unrejected (flag >= 0)
    QString colorFilter;    // "", "red", "yellow", "green", "blue", "purple"
    bool editedOnly = false;
    QString searchQuery;

    bool isDefault() const noexcept {
        return minRating <= 0 && flagFilter == 0 && colorFilter.isEmpty() && !editedOnly && searchQuery.trimmed().isEmpty();
    }
    bool operator==(const LibraryFilterSpec& other) const noexcept {
        return minRating == other.minRating && flagFilter == other.flagFilter &&
               colorFilter == other.colorFilter && editedOnly == other.editedOnly &&
               searchQuery == other.searchQuery;
    }
};

class WorkspaceFolderModel {
public:
    struct EditIndexEntry {
        uint64_t fileSize = 0u;
        int64_t mtimeNs = 0;
        bool hasEdit = false;
        bool hasSnapshots = false;
    };

    struct EditIndexSnapshot {
        QHash<QString, EditIndexEntry> byPath;
        std::vector<uint64_t> candidateSizes;
        QSet<QString> fallbackJsonKeys;
        bool dbLoaded = false;
    };

    WorkspaceFolderModel();
    ~WorkspaceFolderModel();

    void setDataDir(const QString& dataDir);
    QString dataDir() const { return dataDir_; }
    void releaseSharedStore();

    void loadWorkspace();
    bool saveWorkspace() const;

    bool addRootFolder(const QString& dirPath);
    bool removeRootFolder(const QString& dirPath);
    bool toggleFolderExpanded(const QString& dirPath);
    bool selectFolder(const QString& dirPath);
    bool ensureParentFolderTracked(const QString& filePath);

    bool refreshEditedState();
    bool bumpPhotoRevision(const QString& photoPath);
    bool applyResolvedPhotoState(const QString& photoPath, bool isEdited, bool refreshMarks);
    bool hasPotentialNeedsDecision(const QStringList& photoPaths) const;
    // 返回是否有照片保存成功；errorOut 见 PhotoMarkStore::update。
    bool changePhotoMarks(const QStringList& photoPaths, const std::function<void(PhotoCullMetadata&)>& change, QString& errorOut);
    PhotoCullMetadata photoCullMetadata(const QString& photoPath) const;
    PhotoMarkStore& markStore() noexcept { return markStore_; }
    const PhotoMarkStore& markStore() const noexcept { return markStore_; }
    void setFilterSpec(const LibraryFilterSpec& spec);
    const LibraryFilterSpec& filterSpec() const noexcept { return filter_; }
    void rescanActiveFolder();

    QStringList rootFolders() const { return rootFolders_; }
    QString selectedFolderPath() const { return selectedFolderPath_; }
    QString selectedFolderName() const { return selectedFolderName_; }
    const QStringList& photoPaths() const { return photoPaths_; }
    const QStringList& photoNames() const { return photoNames_; }
    const QStringList& pendingIdentityCandidates() const noexcept { return pendingIdentityCandidates_; }
    int totalPhotoCount() const noexcept { return entries_.size(); }
    QStringList filteredPhotoPaths() const;
    QVariantList folderTreeNodes() const { return treeNodes_; }
    QVariantList folderPhotos() const;
    int indexOfPhoto(const QString& filePath) const;

    static QString canonicalizePath(const QString& path);
    static const QStringList& supportedPhotoFilters();

private:
    QString workspaceJsonPath() const;
    void rebuildTreeNodes();
    void appendTreeSubtree(const QString& dirPath, int depth, bool isRoot, QSet<QString>& visited);
    int countDirectPhotos(const QString& dirPath) const;
    QStringList listDirectSubdirs(const QString& dirPath) const;
    std::shared_ptr<SharedEditStore> acquireSharedStore() const;
    EditIndexSnapshot queryEditIndex() const;
    static bool entryMatchesIndex(uint64_t fileSize, int64_t mtimeNs, const EditIndexEntry& idx) noexcept;
    void rebuildEditedFromIndex(const EditIndexSnapshot& index, bool bumpRevisions, bool* outChanged = nullptr);
    static bool detectSidecarXmp(const QString& photoPath);
    bool matchesFilter(const WorkspacePhotoEntry& entry) const;

    QString dataDir_;
    mutable std::shared_ptr<SharedEditStore> sharedStore_;
    PhotoMarkStore markStore_;
    QStringList rootFolders_;
    QSet<QString> expandedPaths_;
    QString selectedFolderPath_;
    QString selectedFolderName_;
    LibraryFilterSpec filter_{};

    QVector<WorkspacePhotoEntry> entries_;
    QStringList photoPaths_;
    QStringList photoNames_;
    QStringList pendingIdentityCandidates_;
    QSet<QString> editedKeys_;
    QHash<QString, int> revisions_;
    QVariantList treeNodes_;
};

}  // namespace rawlab
