#pragma once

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
    void rescanActiveFolder();

    QStringList rootFolders() const { return rootFolders_; }
    QString selectedFolderPath() const { return selectedFolderPath_; }
    QString selectedFolderName() const { return selectedFolderName_; }
    const QStringList& photoPaths() const { return photoPaths_; }
    const QStringList& photoNames() const { return photoNames_; }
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

    QString dataDir_;
    QStringList rootFolders_;
    QSet<QString> expandedPaths_;
    QString selectedFolderPath_;
    QString selectedFolderName_;

    QVector<WorkspacePhotoEntry> entries_;
    QStringList photoPaths_;
    QStringList photoNames_;
    QSet<QString> editedKeys_;
    QHash<QString, int> revisions_;
    QVariantList treeNodes_;
};

}  // namespace rawlab
