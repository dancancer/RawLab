#include "WorkspaceFolderModel.h"

#include "Bridge/EditStoreBridge.h"
#include "Bridge/Store/SharedEditStore.h"
#include "sony2fuji_c.h"
#include "sony2fuji_photo_identity.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QVariantMap>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>

namespace rawlab {
namespace {

constexpr int kMaxTreeDepth = 6;
constexpr int kMaxChildrenPerNode = 128;
constexpr int64_t kIndexMtimeToleranceNs = 1000000000LL;  // 1 秒

bool isPathSameOrUnder(const QString& path, const QString& ancestor) {
    if (path == ancestor) return true;
    if (ancestor == QStringLiteral("/")) return path.startsWith(QLatin1Char('/'));
    return path.startsWith(ancestor + QLatin1Char('/'));
}

QString realpathOrClean(const QString& path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return {};
    const QByteArray utf8 = trimmed.toUtf8();
    char resolved[PATH_MAX];
    if (::realpath(utf8.constData(), resolved) != nullptr) {
        return QDir::cleanPath(QString::fromUtf8(resolved));
    }
    return QDir::cleanPath(QFileInfo(trimmed).absoluteFilePath());
}

void applyMarks(WorkspacePhotoEntry& entry, const PhotoMarks& marks) {
    entry.rating = marks.cull.rating;
    entry.pickFlag = marks.cull.pickFlag;
    entry.colorLabel = marks.cull.colorLabel;
    entry.hasSidecar = marks.hasSidecar;
}

int64_t fileInfoMtimeNs(const QFileInfo& fi) {
    const QDateTime dt = fi.lastModified();
    return dt.isValid() ? (dt.toMSecsSinceEpoch() * 1000000LL) : 0;
}

}  // namespace

WorkspaceFolderModel::WorkspaceFolderModel()
    : dataDir_(EditStoreBridge::defaultXdgDataDir()) {
    markStore_.setDataDir(dataDir_);
}

WorkspaceFolderModel::~WorkspaceFolderModel() {
    releaseSharedStore();
}

QString WorkspaceFolderModel::canonicalizePath(const QString& path) {
    return realpathOrClean(path);
}

const QStringList& WorkspaceFolderModel::supportedPhotoFilters() {
    static const QStringList kFilters = {
        QStringLiteral("*.arw"), QStringLiteral("*.dng"), QStringLiteral("*.cr3"),
        QStringLiteral("*.cr2"), QStringLiteral("*.nef"), QStringLiteral("*.nrw"),
        QStringLiteral("*.raf"), QStringLiteral("*.orf"), QStringLiteral("*.rw2"),
        QStringLiteral("*.pef"), QStringLiteral("*.srw"), QStringLiteral("*.3fr"),
        QStringLiteral("*.iiq"), QStringLiteral("*.fff"), QStringLiteral("*.x3f"),
        QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.png"),
        QStringLiteral("*.tif"), QStringLiteral("*.tiff"), QStringLiteral("*.heic"),
        QStringLiteral("*.heif"), QStringLiteral("*.hif"), QStringLiteral("*.avif"), QStringLiteral("*.webp"),
    };
    return kFilters;
}

void WorkspaceFolderModel::releaseSharedStore() {
    sharedStore_.reset();
}

std::shared_ptr<SharedEditStore> WorkspaceFolderModel::acquireSharedStore() const {
    if (dataDir_.isEmpty()) {
        return {};
    }
    const QString norm = SharedEditStore::normalizeDataDir(dataDir_);
    if (sharedStore_ && sharedStore_->isOpen() && sharedStore_->dataDir() == norm) {
        return sharedStore_;
    }
    sharedStore_ = SharedEditStore::acquire(norm);
    return sharedStore_;
}

void WorkspaceFolderModel::setDataDir(const QString& dataDir) {
    const QString next = SharedEditStore::normalizeDataDir(dataDir);
    if (next != dataDir_) {
        sharedStore_.reset();
        dataDir_ = next;
    }
    markStore_.setDataDir(dataDir_);
    const EditIndexSnapshot index = queryEditIndex();
    rebuildEditedFromIndex(index, false);
}

QString WorkspaceFolderModel::workspaceJsonPath() const {
    return QDir(dataDir_).filePath(QStringLiteral("workspace.json"));
}

void WorkspaceFolderModel::loadWorkspace() {
    rootFolders_.clear();
    expandedPaths_.clear();
    selectedFolderPath_.clear();
    selectedFolderName_.clear();
    entries_.clear();
    photoPaths_.clear();
    photoNames_.clear();
    pendingIdentityCandidates_.clear();

    const QString wsPath = workspaceJsonPath();
    QFile f(wsPath);
    if (f.exists() && !QFileInfo(wsPath).isSymLink() && f.open(QIODevice::ReadOnly)) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject root = doc.object();
            const QJsonArray roots = root.value(QStringLiteral("roots")).toArray();
            for (const QJsonValue& val : roots) {
                const QString canon = canonicalizePath(val.toString());
                if (!canon.isEmpty() && QFileInfo(canon).isDir() && !rootFolders_.contains(canon)) {
                    rootFolders_.push_back(canon);
                }
            }
            const QJsonArray expanded = root.value(QStringLiteral("expanded")).toArray();
            for (const QJsonValue& val : expanded) {
                const QString canon = canonicalizePath(val.toString());
                if (!canon.isEmpty() && QFileInfo(canon).isDir()) {
                    expandedPaths_.insert(canon);
                }
            }
            const QString lastSel = canonicalizePath(root.value(QStringLiteral("selected")).toString());
            if (!lastSel.isEmpty() && QFileInfo(lastSel).isDir()) {
                selectedFolderPath_ = lastSel;
            }
        }
    }

    if (selectedFolderPath_.isEmpty() && !rootFolders_.isEmpty()) {
        selectedFolderPath_ = rootFolders_.constFirst();
    }
    if (!selectedFolderPath_.isEmpty()) {
        rescanActiveFolder();
    }
    rebuildTreeNodes();
}

bool WorkspaceFolderModel::saveWorkspace() const {
    if (dataDir_.isEmpty()) {
        return false;
    }
    const QString path = workspaceJsonPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (QFileInfo(path).isSymLink()) {
        return false;
    }

    QJsonArray rootsArr;
    for (const QString& r : rootFolders_) {
        rootsArr.append(r);
    }
    QStringList expandedSorted(expandedPaths_.begin(), expandedPaths_.end());
    std::sort(expandedSorted.begin(), expandedSorted.end());
    QJsonArray expandedArr;
    for (const QString& e : expandedSorted) {
        expandedArr.append(e);
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("roots"), rootsArr);
    obj.insert(QStringLiteral("expanded"), expandedArr);
    obj.insert(QStringLiteral("selected"), selectedFolderPath_);

    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    QSaveFile save(path);
    if (!save.open(QIODevice::WriteOnly | QIODevice::Truncate) || save.write(bytes) != bytes.size()) {
        return false;
    }
    return save.commit();
}

bool WorkspaceFolderModel::addRootFolder(const QString& dirPath) {
    const QString canon = canonicalizePath(dirPath);
    if (canon.isEmpty() || !QFileInfo(canon).isDir()) {
        return false;
    }
    bool added = false;
    if (!rootFolders_.contains(canon)) {
        rootFolders_.push_back(canon);
        added = true;
    }
    if (selectedFolderPath_.isEmpty()) {
        selectedFolderPath_ = canon;
        rescanActiveFolder();
    }
    rebuildTreeNodes();
    (void)saveWorkspace();
    return added;
}

bool WorkspaceFolderModel::removeRootFolder(const QString& dirPath) {
    const QString canon = canonicalizePath(dirPath);
    const int idx = rootFolders_.indexOf(canon);
    if (idx < 0) {
        return false;
    }
    rootFolders_.removeAt(idx);
    for (auto it = expandedPaths_.begin(); it != expandedPaths_.end(); ) {
        if (isPathSameOrUnder(*it, canon)) {
            bool underRemainingRoot = false;
            for (const QString& remaining : rootFolders_) {
                if (isPathSameOrUnder(*it, remaining)) {
                    underRemainingRoot = true;
                    break;
                }
            }
            if (!underRemainingRoot) {
                it = expandedPaths_.erase(it);
                continue;
            }
        }
        ++it;
    }

    const bool selectedRemoved = isPathSameOrUnder(selectedFolderPath_, canon);
    if (selectedRemoved) {
        selectedFolderPath_ = rootFolders_.isEmpty() ? QString() : rootFolders_.constFirst();
        rescanActiveFolder();
    }
    rebuildTreeNodes();
    (void)saveWorkspace();
    return true;
}

bool WorkspaceFolderModel::toggleFolderExpanded(const QString& dirPath) {
    const QString canon = canonicalizePath(dirPath);
    if (canon.isEmpty() || !QFileInfo(canon).isDir()) {
        return false;
    }
    if (expandedPaths_.contains(canon)) {
        expandedPaths_.remove(canon);
    } else {
        expandedPaths_.insert(canon);
    }
    rebuildTreeNodes();
    (void)saveWorkspace();
    return true;
}

bool WorkspaceFolderModel::selectFolder(const QString& dirPath) {
    const QString canon = canonicalizePath(dirPath);
    if (canon.isEmpty() || !QFileInfo(canon).isDir()) {
        return false;
    }
    bool underExistingRoot = false;
    for (const QString& root : rootFolders_) {
        if (isPathSameOrUnder(canon, root)) {
            underExistingRoot = true;
            // 展开根到所选子文件夹的祖先链，保证目录树可见。
            QString cur = QFileInfo(canon).absolutePath();
            while (!cur.isEmpty() && isPathSameOrUnder(cur, root)) {
                expandedPaths_.insert(cur);
                if (cur == root) break;
                const QString parent = QFileInfo(cur).absolutePath();
                if (parent == cur) break;
                cur = parent;
            }
            break;
        }
    }
    if (!underExistingRoot) {
        rootFolders_.push_back(canon);
    }
    selectedFolderPath_ = canon;
    rescanActiveFolder();
    rebuildTreeNodes();
    (void)saveWorkspace();
    return true;
}

bool WorkspaceFolderModel::ensureParentFolderTracked(const QString& filePath) {
    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        return false;
    }
    const QString parent = canonicalizePath(fi.absolutePath());
    if (parent.isEmpty()) {
        return false;
    }
    if (selectedFolderPath_ == parent && !entries_.isEmpty()) {
        return false;
    }
    return selectFolder(parent);
}

bool WorkspaceFolderModel::entryMatchesIndex(uint64_t fileSize, int64_t mtimeNs, const EditIndexEntry& idx) noexcept {
    if (!idx.hasEdit || idx.fileSize == 0u || fileSize != idx.fileSize) return false;
    const int64_t diff = (mtimeNs >= idx.mtimeNs) ? (mtimeNs - idx.mtimeNs) : (idx.mtimeNs - mtimeNs);
    return diff <= kIndexMtimeToleranceNs;
}

void WorkspaceFolderModel::rebuildEditedFromIndex(const EditIndexSnapshot& index, bool bumpRevisions, bool* outChanged) {
    QSet<QString> nextEdited;
    QStringList nextCandidates;
    bool changed = false;

    for (auto& entry : entries_) {
        bool editedNow = false;
        bool hasMismatchedSamePath = false;
        if (index.dbLoaded) {
            const auto it = index.byPath.constFind(entry.canonicalPath);
            if (it != index.byPath.constEnd()) {
                if (entryMatchesIndex(entry.fileSize, entry.mtimeNs, *it)) {
                    editedNow = true;
                } else {
                    hasMismatchedSamePath = true;
                }
            }
            if (!editedNow) {
                const bool sizeMatchesCandidate =
                    entry.fileSize > 0u &&
                    !index.candidateSizes.empty() &&
                    std::binary_search(index.candidateSizes.begin(), index.candidateSizes.end(), entry.fileSize);
                if (sizeMatchesCandidate || hasMismatchedSamePath) {
                    nextCandidates.push_back(entry.path);
                }
            }
        } else {
            editedNow = index.fallbackJsonKeys.contains(entry.canonicalPath);
        }

        if (editedNow) {
            nextEdited.insert(entry.canonicalPath);
        }
        if (entry.isEdited != editedNow) {
            entry.isEdited = editedNow;
            if (bumpRevisions) {
                entry.editRevision = revisions_.value(entry.canonicalPath, 0) + 1;
                revisions_.insert(entry.canonicalPath, entry.editRevision);
            }
            changed = true;
        }
    }

    if (nextEdited != editedKeys_) changed = true;
    editedKeys_ = std::move(nextEdited);
    pendingIdentityCandidates_ = std::move(nextCandidates);
    if (outChanged != nullptr) *outChanged = changed;
}

bool WorkspaceFolderModel::refreshEditedState() {
    const EditIndexSnapshot index = queryEditIndex();
    bool changed = false;
    rebuildEditedFromIndex(index, true, &changed);
    return changed;
}

bool WorkspaceFolderModel::bumpPhotoRevision(const QString& photoPath) {
    const QString canon = canonicalizePath(photoPath);
    if (canon.isEmpty()) return false;
    const int nextRev = revisions_.value(canon, 0) + 1;
    revisions_.insert(canon, nextRev);
    const EditIndexSnapshot index = queryEditIndex();
    for (auto& entry : entries_) {
        if (entry.canonicalPath != canon) continue;
        entry.editRevision = nextRev;
        if (index.dbLoaded) {
            const auto it = index.byPath.constFind(canon);
            entry.isEdited = (it != index.byPath.constEnd() &&
                              entryMatchesIndex(entry.fileSize, entry.mtimeNs, *it));
        } else {
            entry.isEdited = index.fallbackJsonKeys.contains(canon);
        }
        if (entry.isEdited) editedKeys_.insert(canon);
        else editedKeys_.remove(canon);
        return true;
    }
    return false;
}

bool WorkspaceFolderModel::applyResolvedPhotoState(const QString& photoPath, bool isEdited, bool refreshMarks) {
    const QString canon = canonicalizePath(photoPath);
    if (canon.isEmpty()) {
        return false;
    }
    bool changed = false;
    PhotoMarkStore::ReadCache markCache;
    for (auto& entry : entries_) {
        if (entry.canonicalPath != canon) {
            continue;
        }
        if (entry.isEdited != isEdited) {
            entry.isEdited = isEdited;
            entry.editRevision = revisions_.value(canon, 0) + 1;
            revisions_.insert(canon, entry.editRevision);
            if (isEdited) editedKeys_.insert(canon);
            else editedKeys_.remove(canon);
            changed = true;
        }
        if (refreshMarks) {
            const PhotoMarks updated = markStore_.read(entry.path, entry.canonicalPath, markCache);
            if (entry.rating != updated.cull.rating ||
                entry.pickFlag != updated.cull.pickFlag ||
                entry.colorLabel != updated.cull.colorLabel ||
                entry.hasSidecar != updated.hasSidecar) {
                applyMarks(entry, updated);
                changed = true;
            }
        }
        break;
    }
    return changed;
}

bool WorkspaceFolderModel::hasPotentialNeedsDecision(const QStringList& photoPaths) const {
    if (photoPaths.isEmpty()) {
        return false;
    }
    const EditIndexSnapshot index = queryEditIndex();
    if (!index.dbLoaded || index.byPath.isEmpty()) {
        return false;
    }
    for (const QString& path : photoPaths) {
        const QString canon = canonicalizePath(path);
        const auto it = index.byPath.constFind(canon);
        if (it == index.byPath.constEnd() || !it->hasEdit) {
            continue;
        }
        const QFileInfo fi(canon);
        if (!fi.exists() || !fi.isFile()) {
            continue;
        }
        const uint64_t fSize = static_cast<uint64_t>(std::max<qint64>(0, fi.size()));
        const int64_t mtimeNs = fileInfoMtimeNs(fi);
        if (!entryMatchesIndex(fSize, mtimeNs, *it)) {
            return true;
        }
    }
    return false;
}

bool WorkspaceFolderModel::changePhotoMarks(
    const QStringList& photoPaths,
    const std::function<void(PhotoCullMetadata&)>& change,
    QString& errorOut
) {
    const QHash<QString, PhotoMarks> saved = markStore_.update(photoPaths, change, errorOut);
    for (auto& entry : entries_) {
        const auto it = saved.constFind(entry.canonicalPath);
        if (it != saved.constEnd()) applyMarks(entry, *it);
    }
    return !saved.isEmpty();
}

PhotoCullMetadata WorkspaceFolderModel::photoCullMetadata(const QString& photoPath) const {
    const QString canon = canonicalizePath(photoPath);
    for (const auto& entry : entries_) {
        if (entry.canonicalPath == canon || entry.path == photoPath) {
            return PhotoCullMetadata{entry.rating, entry.pickFlag, entry.colorLabel};
        }
    }
    PhotoMarkStore::ReadCache cache;
    return markStore_.read(photoPath, canon, cache).cull;
}

void WorkspaceFolderModel::setFilterSpec(const LibraryFilterSpec& spec) {
    filter_ = spec;
    filter_.minRating = std::clamp(filter_.minRating, 0, 5);
    filter_.colorFilter = XmpSidecarMetadata::normalizeColorLabel(filter_.colorFilter);
}

bool WorkspaceFolderModel::matchesFilter(const WorkspacePhotoEntry& e) const {
    if (filter_.minRating > 0 && e.rating < filter_.minRating) return false;
    if (filter_.flagFilter == 1 && e.pickFlag != 1) return false;
    if (filter_.flagFilter == -1 && e.pickFlag != -1) return false;
    if (filter_.flagFilter == 2 && e.pickFlag < 0) return false;
    if (!filter_.colorFilter.isEmpty() && e.colorLabel != filter_.colorFilter) return false;
    if (filter_.editedOnly && !e.isEdited) return false;
    const QString q = filter_.searchQuery.trimmed();
    if (!q.isEmpty() && !e.name.contains(q, Qt::CaseInsensitive)) return false;
    return true;
}

QStringList WorkspaceFolderModel::filteredPhotoPaths() const {
    QStringList out;
    out.reserve(entries_.size());
    for (const auto& e : entries_) {
        if (matchesFilter(e)) {
            out.push_back(e.path);
        }
    }
    return out;
}

void WorkspaceFolderModel::rescanActiveFolder() {
    entries_.clear();
    photoPaths_.clear();
    photoNames_.clear();
    pendingIdentityCandidates_.clear();

    if (selectedFolderPath_.isEmpty() || !QFileInfo(selectedFolderPath_).isDir()) {
        selectedFolderName_.clear();
        return;
    }

    QDir dir(selectedFolderPath_);
    selectedFolderName_ = dir.dirName().isEmpty() ? selectedFolderPath_ : dir.dirName();
    const QFileInfoList files = dir.entryInfoList(
        supportedPhotoFilters(),
        QDir::Files | QDir::Readable,
        QDir::Name | QDir::IgnoreCase
    );
    const EditIndexSnapshot index = queryEditIndex();

    entries_.reserve(files.size());
    photoPaths_.reserve(files.size());
    photoNames_.reserve(files.size());
    editedKeys_.clear();
    PhotoMarkStore::ReadCache markCache;
    for (const QFileInfo& fi : files) {
        WorkspacePhotoEntry e;
        e.path = QDir::cleanPath(fi.absoluteFilePath());
        // 文件夹本身已经是 realpath；普通文件免调一次 realpath，符号链接才解析目标路径。
        e.canonicalPath = fi.isSymLink() ? canonicalizePath(e.path) : e.path;
        e.name = fi.fileName();
        e.fileSize = static_cast<uint64_t>(std::max<qint64>(0, fi.size()));
        e.mtimeNs = fileInfoMtimeNs(fi);

        bool hasMismatchedSamePath = false;
        if (index.dbLoaded) {
            const auto it = index.byPath.constFind(e.canonicalPath);
            if (it != index.byPath.constEnd()) {
                if (entryMatchesIndex(e.fileSize, e.mtimeNs, *it)) {
                    e.isEdited = true;
                } else {
                    hasMismatchedSamePath = true;
                }
            }
            if (!e.isEdited) {
                const bool sizeMatchesCandidate =
                    e.fileSize > 0u &&
                    !index.candidateSizes.empty() &&
                    std::binary_search(index.candidateSizes.begin(), index.candidateSizes.end(), e.fileSize);
                if (sizeMatchesCandidate || hasMismatchedSamePath) {
                    pendingIdentityCandidates_.push_back(e.path);
                }
            }
        } else {
            e.isEdited = index.fallbackJsonKeys.contains(e.canonicalPath);
        }

        if (e.isEdited) {
            editedKeys_.insert(e.canonicalPath);
        }
        applyMarks(e, markStore_.read(e.path, e.canonicalPath, markCache));
        e.editRevision = revisions_.value(e.canonicalPath, e.isEdited ? 1 : 0);
        photoPaths_.push_back(e.path);
        photoNames_.push_back(e.name);
        entries_.push_back(std::move(e));
    }
}

QVariantList WorkspaceFolderModel::folderPhotos() const {
    QVariantList out;
    out.reserve(entries_.size());
    for (int i = 0; i < entries_.size(); ++i) {
        const WorkspacePhotoEntry& e = entries_.at(i);
        if (!matchesFilter(e)) {
            continue;
        }
        QVariantMap row;
        row.insert(QStringLiteral("index"), i);
        row.insert(QStringLiteral("path"), e.path);
        row.insert(QStringLiteral("canonicalPath"), e.canonicalPath);
        row.insert(QStringLiteral("name"), e.name);
        row.insert(QStringLiteral("isEdited"), e.isEdited);
        row.insert(QStringLiteral("hasSidecar"), e.hasSidecar);
        row.insert(QStringLiteral("editRevision"), e.editRevision);
        row.insert(QStringLiteral("rating"), e.rating);
        row.insert(QStringLiteral("pickFlag"), e.pickFlag);
        row.insert(QStringLiteral("colorLabel"), e.colorLabel);
        out.push_back(row);
    }
    return out;
}

int WorkspaceFolderModel::indexOfPhoto(const QString& filePath) const {
    const QString canon = canonicalizePath(filePath);
    if (canon.isEmpty()) {
        return -1;
    }
    for (int i = 0; i < entries_.size(); ++i) {
        if (entries_.at(i).canonicalPath == canon || entries_.at(i).path == filePath) {
            return i;
        }
    }
    return -1;
}

void WorkspaceFolderModel::rebuildTreeNodes() {
    treeNodes_.clear();
    QSet<QString> visited;
    for (const QString& root : rootFolders_) {
        if (!QFileInfo(root).isDir()) {
            continue;
        }
        appendTreeSubtree(root, 0, true, visited);
    }
}

void WorkspaceFolderModel::appendTreeSubtree(
    const QString& dirPath,
    int depth,
    bool isRoot,
    QSet<QString>& visited
) {
    if (depth > kMaxTreeDepth || visited.contains(dirPath)) {
        return;
    }
    visited.insert(dirPath);

    const QDir dir(dirPath);
    const QString name = dir.dirName().isEmpty() ? dirPath : dir.dirName();
    const QStringList subdirs = listDirectSubdirs(dirPath);
    const bool expanded = expandedPaths_.contains(dirPath);

    QVariantMap node;
    node.insert(QStringLiteral("path"), dirPath);
    node.insert(QStringLiteral("name"), name);
    node.insert(QStringLiteral("depth"), depth);
    node.insert(QStringLiteral("isRoot"), isRoot);
    node.insert(QStringLiteral("hasSubdirs"), (depth < kMaxTreeDepth) && !subdirs.isEmpty());
    node.insert(QStringLiteral("expanded"), expanded);
    node.insert(QStringLiteral("selected"), dirPath == selectedFolderPath_);
    node.insert(QStringLiteral("photoCount"), countDirectPhotos(dirPath));
    treeNodes_.push_back(node);

    if (expanded) {
        for (const QString& child : subdirs) {
            appendTreeSubtree(child, depth + 1, false, visited);
        }
    }
}

int WorkspaceFolderModel::countDirectPhotos(const QString& dirPath) const {
    if (dirPath == selectedFolderPath_) {
        return entries_.size();
    }
    QDir dir(dirPath);
    return static_cast<int>(dir.entryList(supportedPhotoFilters(), QDir::Files | QDir::Readable).size());
}

QStringList WorkspaceFolderModel::listDirectSubdirs(const QString& dirPath) const {
    QDir dir(dirPath);
    const QFileInfoList subs = dir.entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable | QDir::NoSymLinks,
        QDir::Name | QDir::IgnoreCase
    );
    QStringList out;
    out.reserve(std::min<int>(subs.size(), kMaxChildrenPerNode));
    for (const QFileInfo& fi : subs) {
        if (fi.isSymLink() || fi.fileName().startsWith(QLatin1Char('.'))) {
            continue;
        }
        out.push_back(canonicalizePath(fi.absoluteFilePath()));
        if (out.size() >= kMaxChildrenPerNode) {
            break;
        }
    }
    return out;
}

WorkspaceFolderModel::EditIndexSnapshot WorkspaceFolderModel::queryEditIndex() const {
    EditIndexSnapshot snap{};
    if (dataDir_.isEmpty()) {
        return snap;
    }

    const QString editsDbPath = QDir(dataDir_).filePath(QStringLiteral("Edits/edits.db"));
    if (QFileInfo::exists(editsDbPath)) {
        const std::shared_ptr<SharedEditStore> store = acquireSharedStore();
        if (store && store->isOpen()) {
            sony2fuji_blob blob{};
            if (sony2fuji_edits_list_index(store->rawHandle(), &blob) == SONY2FUJI_STATUS_OK &&
                blob.data != nullptr && blob.size_bytes > 0u) {
                const QJsonDocument doc = QJsonDocument::fromJson(
                    QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
                );
                if (doc.isObject()) {
                    snap.dbLoaded = true;
                    const QJsonObject obj = doc.object();
                    const QJsonArray entriesArr = obj.value(QStringLiteral("entries")).toArray();
                    snap.byPath.reserve(entriesArr.size());
                    for (const QJsonValue& v : entriesArr) {
                        const QJsonObject item = v.toObject();
                        const QString pk = QDir::cleanPath(item.value(QStringLiteral("photo_key")).toString());
                        if (pk.isEmpty()) continue;
                        EditIndexEntry entry{};
                        entry.fileSize = static_cast<uint64_t>(
                            std::max<qint64>(0, item.value(QStringLiteral("file_size")).toVariant().toLongLong())
                        );
                        entry.mtimeNs = item.value(QStringLiteral("mtime_ns")).toVariant().toLongLong();
                        entry.hasEdit = item.value(QStringLiteral("has_edit")).toBool(false);
                        entry.hasSnapshots = item.value(QStringLiteral("has_snapshots")).toBool(false);
                        // 只有快照、没有编辑记录的不算“已编辑”，不写入 byPath（仅靠 candidate_sizes 做后台接回）。
                        if (entry.hasEdit) {
                            snap.byPath.insert(pk, entry);
                        }
                    }
                    const QJsonArray sizesArr = obj.value(QStringLiteral("candidate_sizes")).toArray();
                    snap.candidateSizes.reserve(static_cast<size_t>(sizesArr.size()));
                    for (const QJsonValue& sv : sizesArr) {
                        const qint64 sz = sv.toVariant().toLongLong();
                        if (sz > 0) {
                            snap.candidateSizes.push_back(static_cast<uint64_t>(sz));
                        }
                    }
                    if (!std::is_sorted(snap.candidateSizes.begin(), snap.candidateSizes.end())) {
                        std::sort(snap.candidateSizes.begin(), snap.candidateSizes.end());
                    }
                }
            }
            sony2fuji_release_blob(&blob);
        }
    }

    if (!snap.dbLoaded) {
        const QString editsJson = QDir(dataDir_).filePath(QStringLiteral("Edits/edits.json"));
        QFile jf(editsJson);
        if (jf.exists() && !QFileInfo(editsJson).isSymLink() && jf.open(QIODevice::ReadOnly)) {
            QJsonParseError err{};
            const QJsonDocument doc = QJsonDocument::fromJson(jf.readAll(), &err);
            if (err.error == QJsonParseError::NoError && doc.isObject()) {
                const QJsonObject recs = doc.object().value(QStringLiteral("records")).toObject();
                for (auto it = recs.constBegin(); it != recs.constEnd(); ++it) {
                    const QString k = QDir::cleanPath(it.key());
                    if (!k.isEmpty()) {
                        snap.fallbackJsonKeys.insert(k);
                    }
                }
            }
        }
    }
    return snap;
}

bool WorkspaceFolderModel::detectSidecarXmp(const QString& photoPath) {
    const QFileInfo fi(photoPath);
    const QDir dir = fi.absoluteDir();
    const QString sidecarBase = dir.filePath(fi.completeBaseName() + QStringLiteral(".xmp"));
    if (QFileInfo::exists(sidecarBase) || QFileInfo::exists(dir.filePath(fi.completeBaseName() + QStringLiteral(".XMP")))) {
        return true;
    }
    const QString sidecarFull = photoPath + QStringLiteral(".xmp");
    return QFileInfo::exists(sidecarFull) || QFileInfo::exists(photoPath + QStringLiteral(".XMP"));
}

}  // namespace rawlab
