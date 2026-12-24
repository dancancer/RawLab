#pragma once

#include "PhotoMarkStore.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>

namespace rawlab {

struct WorkspacePhotoEntry {
    QString path;
    QString canonicalPath;
    QString name;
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
    WorkspaceFolderModel();

    void setDataDir(const QString& dataDir);
    QString dataDir() const { return dataDir_; }

    void loadWorkspace();
    bool saveWorkspace() const;

    bool addRootFolder(const QString& dirPath);
    bool removeRootFolder(const QString& dirPath);
    bool toggleFolderExpanded(const QString& dirPath);
    bool selectFolder(const QString& dirPath);
    bool ensureParentFolderTracked(const QString& filePath);

    bool refreshEditedState();
    bool bumpPhotoRevision(const QString& photoPath);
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
    QSet<QString> queryEditedCanonicalKeys() const;
    static bool detectSidecarXmp(const QString& photoPath);
    bool matchesFilter(const WorkspacePhotoEntry& entry) const;

    QString dataDir_;
    PhotoMarkStore markStore_;
    QStringList rootFolders_;
    QSet<QString> expandedPaths_;
    QString selectedFolderPath_;
    QString selectedFolderName_;
    LibraryFilterSpec filter_{};

    QVector<WorkspacePhotoEntry> entries_;
    QStringList photoPaths_;
    QStringList photoNames_;
    QSet<QString> editedKeys_;
    QHash<QString, int> revisions_;
    QVariantList treeNodes_;
};

}  // namespace rawlab
