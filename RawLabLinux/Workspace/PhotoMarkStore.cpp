#include "PhotoMarkStore.h"

#include "Bridge/LocalizedText.h"
#include "PhotoFileIdentity.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <QMap>
#include <QSaveFile>

#include <algorithm>

namespace rawlab {
namespace {

constexpr QLatin1StringView kMarks("marks");
constexpr QLatin1StringView kIdentity("identity");
constexpr QLatin1StringView kModifiedMs("modifiedMs");

void writeCull(QJsonObject& obj, const PhotoCullMetadata& cull) {
    obj.insert(QStringLiteral("rating"), cull.rating);
    obj.insert(QStringLiteral("pickFlag"), cull.pickFlag);
    obj.insert(QStringLiteral("colorLabel"), cull.colorLabel);
}

PhotoCullMetadata readCull(const QJsonObject& obj) {
    PhotoCullMetadata cull;
    cull.rating = obj.value(QStringLiteral("rating")).toInt();
    cull.pickFlag = obj.value(QStringLiteral("pickFlag")).toInt();
    cull.colorLabel = obj.value(QStringLiteral("colorLabel")).toString();
    return cull.normalized();
}

// 文件不存在时得到空对象；读不出来或内容不对时返回 false，调用方不能再往里写。
bool loadObject(const QString& path, QJsonObject& out) {
    out = {};
    const QFileInfo info(path);
    if (info.isSymLink()) return false;
    if (!info.exists()) return true;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) return false;
    out = doc.object();
    return !out.contains(kMarks) || out.value(kMarks).isObject();
}

bool saveObject(const QString& path, const QJsonObject& obj) {
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

bool recordMatches(const QJsonObject& record, const PosixFileIdentity& identity) {
    return !record.isEmpty() && sameFileIdentity(record.value(kIdentity).toObject(), identity);
}

PhotoCullMetadata resolve(const QJsonObject& record, const PosixFileIdentity& identity, const SidecarCull& sidecar) {
    if (!recordMatches(record, identity)) return sidecar.cull;
    PhotoCullMetadata cull = readCull(record);
    if (sidecar.modifiedMs <= record.value(kModifiedMs).toInteger()) return cull;
    // 别的软件不一定三项都写，没写的不能当成被清掉。
    if (sidecar.hasRating) cull.rating = sidecar.cull.rating;
    // “淘汰”在 .xmp 里常写成 Rating=-1，所以写了 0 星以上就等于说这张没有被淘汰。
    if (sidecar.hasPickFlag) cull.pickFlag = sidecar.cull.pickFlag;
    else if (sidecar.hasRating) cull.pickFlag = std::max(cull.pickFlag, 0);
    if (sidecar.hasColorLabel) cull.colorLabel = sidecar.cull.colorLabel;
    return cull;
}

// .xmp 的时间可能比本机时钟快（网络硬盘），不取较大值的话刚做的标记会被它盖住。
void stampRecord(QJsonObject& record, const PhotoCullMetadata& cull, const SidecarCull& sidecar) {
    writeCull(record, cull);
    record.insert(kModifiedMs, std::max(QDateTime::currentMSecsSinceEpoch(), sidecar.modifiedMs));
}

QString cannotAccessFiles() { return localizedText(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")); }

}  // namespace

void PhotoMarkStore::setDataDir(const QString& dataDir) {
    dataDir_ = dataDir;
    QJsonObject settings;
    (void)loadObject(settingsPath(), settings);
    writesXmp_ = settings.value(QStringLiteral("write_xmp")).toBool(false);
}

QString PhotoMarkStore::settingsPath() const {
    return QDir(dataDir_).filePath(QStringLiteral("Marks/settings.json"));
}

QString PhotoMarkStore::folderFilePath(const QString& canonicalFolder) const {
    const QByteArray hash = QCryptographicHash::hash(canonicalFolder.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QDir(dataDir_).filePath(QStringLiteral("Marks/%1.json").arg(QString::fromLatin1(hash)));
}

bool PhotoMarkStore::setWritesXmp(bool enabled) {
    if (enabled == writesXmp_) return true;
    QJsonObject settings;
    (void)loadObject(settingsPath(), settings);
    settings.insert(QStringLiteral("version"), 1);
    settings.insert(QStringLiteral("write_xmp"), enabled);
    if (!QDir(dataDir_).mkpath(QStringLiteral("Marks")) || !saveObject(settingsPath(), settings)) return false;
    writesXmp_ = enabled;
    return true;
}

PhotoMarks PhotoMarkStore::read(const QString& photoPath, const QString& canonicalPath, ReadCache& cache) const {
    const SidecarCull sidecar = XmpSidecarMetadata::readSidecarCull(photoPath, &cache.siblings);
    const QString folder = QFileInfo(canonicalPath).path();
    auto it = cache.folders.constFind(folder);
    if (it == cache.folders.constEnd()) {
        // 标记文件坏了就只用 .xmp；真正做标记时会报错，不会盖掉它。
        QJsonObject root;
        (void)loadObject(folderFilePath(folder), root);
        it = cache.folders.insert(folder, root.value(kMarks).toObject());
    }
    const QJsonObject record = it->value(canonicalPath).toObject();
    if (record.isEmpty()) return {sidecar.cull, sidecar.exists};
    return {resolve(record, readPosixFileIdentity(photoPath), sidecar), sidecar.exists};
}

QHash<QString, PhotoMarks> PhotoMarkStore::update(
    const QStringList& photoPaths,
    const std::function<void(PhotoCullMetadata&)>& change,
    QString& errorOut
) const {
    QHash<QString, PhotoMarks> saved;
    QMap<QString, QStringList> byFolder;  // 按真实路径分组，指向别处的符号链接跟着原文件走
    for (const QString& path : photoPaths) {
        const PosixFileIdentity identity = readPosixFileIdentity(path);
        if (identity.valid) byFolder[QFileInfo(identity.path).path()].push_back(path);
        else errorOut = cannotAccessFiles();
    }
    for (auto it = byFolder.constBegin(); it != byFolder.constEnd(); ++it) {
        updateFolder(it.key(), it.value(), change, saved, errorOut);
    }
    return saved;
}

void PhotoMarkStore::updateFolder(
    const QString& canonicalFolder,
    const QStringList& photoPaths,
    const std::function<void(PhotoCullMetadata&)>& change,
    QHash<QString, PhotoMarks>& saved,
    QString& errorOut
) const {
    const QString path = folderFilePath(canonicalFolder);
    QLockFile lock(path + QStringLiteral(".lock"));
    // 一次给很多照片写 .xmp 可能超过十几秒，时限太短会被别的窗口当成残留锁抢走；程序崩溃留下的锁按进程号就能认出来。
    lock.setStaleLockTime(300000);
    if (!QDir(dataDir_).mkpath(QStringLiteral("Marks")) || !lock.tryLock(10000)) {
        errorOut = cannotAccessFiles();
        return;
    }
    QJsonObject root;
    if (!loadObject(path, root)) {
        errorOut = localizedText(QStringLiteral("标记没有保存，标记文件已损坏：{0}")).replace(QStringLiteral("{0}"), path);
        return;
    }

    QJsonObject marks = root.value(kMarks).toObject();
    QHash<QString, PhotoMarks> changed;
    SiblingPhotoCache siblings;
    for (const QString& photoPath : photoPaths) {
        const PosixFileIdentity identity = readPosixFileIdentity(photoPath);
        QJsonObject record = marks.value(identity.path).toObject();
        if (!recordMatches(record, identity)) record = {};
        SidecarCull sidecar = XmpSidecarMetadata::readSidecarCull(photoPath, &siblings);
        PhotoCullMetadata cull = resolve(record, identity, sidecar);
        change(cull);
        cull = cull.normalized();
        // .xmp 也在锁里写，否则两个窗口先后写同一个文件时，晚到的旧内容会盖掉新标记。
        if (writesXmp_) {
            const SidecarCull before = sidecar;
            const QStringList sharing = XmpSidecarMetadata::photosSharingSidecar(photoPath, &siblings);
            if (XmpSidecarMetadata::writeSidecar(photoPath, cull, nullptr, &siblings)) {
                sidecar = XmpSidecarMetadata::readSidecarCull(photoPath, &siblings);
                // 共用这个 .xmp 的另一张照片已有自己的标记时，不能被这次写入盖掉。
                for (const QString& other : sharing) {
                    const PosixFileIdentity otherIdentity = readPosixFileIdentity(other);
                    QJsonObject otherRecord = marks.value(otherIdentity.path).toObject();
                    if (!recordMatches(otherRecord, otherIdentity)) continue;
                    stampRecord(otherRecord, resolve(otherRecord, otherIdentity, before), sidecar);
                    marks.insert(otherIdentity.path, otherRecord);
                }
            } else {
                errorOut = localizedText(QStringLiteral("没能写入 .xmp 文件，标记只保存在 RawLab 里"));
            }
        }
        // 清空标记也要留下记录，这样旧 .xmp 里的标记不会又冒出来。
        stampRecord(record, cull, sidecar);
        record.insert(kIdentity, identityToJson(identity));
        marks.insert(identity.path, record);
        changed.insert(identity.path, {cull, sidecar.exists});
    }
    if (!root.contains(QStringLiteral("version"))) root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("folder"), canonicalFolder);
    root.insert(kMarks, marks);
    if (!saveObject(path, root)) {
        errorOut = cannotAccessFiles();
        return;
    }
    saved.insert(changed);
}

bool PhotoMarkStore::copyMarksIfMissing(const QString& fromCanonicalPath, const QString& toPhotoPath) const {
    if (dataDir_.isEmpty() || fromCanonicalPath.trimmed().isEmpty()) {
        return false;
    }
    const PosixFileIdentity toIdentity = readPosixFileIdentity(toPhotoPath);
    if (!toIdentity.valid) {
        return false;
    }
    const QString fromKey = QDir::cleanPath(fromCanonicalPath);
    if (fromKey == toIdentity.path) {
        return false;
    }

    const QString fromFolder = QFileInfo(fromKey).path();
    const QString toFolder = QFileInfo(toIdentity.path).path();
    const bool sameFolder = (fromFolder == toFolder);

    QJsonObject srcRecord;
    if (!sameFolder) {
        QJsonObject srcRoot;
        if (!loadObject(folderFilePath(fromFolder), srcRoot)) {
            return false;
        }
        srcRecord = srcRoot.value(kMarks).toObject().value(fromKey).toObject();
        const PhotoCullMetadata srcCull = readCull(srcRecord);
        if (srcRecord.isEmpty() || (srcCull.rating == 0 && srcCull.pickFlag == 0 && srcCull.colorLabel.isEmpty())) {
            return false;
        }
    }

    const QString dstPath = folderFilePath(toFolder);
    QLockFile lock(dstPath + QStringLiteral(".lock"));
    lock.setStaleLockTime(300000);
    if (!QDir(dataDir_).mkpath(QStringLiteral("Marks")) || !lock.tryLock(10000)) {
        return false;
    }
    QJsonObject dstRoot;
    if (!loadObject(dstPath, dstRoot)) {
        return false;
    }

    QJsonObject dstMarks = dstRoot.value(kMarks).toObject();
    if (sameFolder) {
        srcRecord = dstMarks.value(fromKey).toObject();
        const PhotoCullMetadata srcCull = readCull(srcRecord);
        if (srcRecord.isEmpty() || (srcCull.rating == 0 && srcCull.pickFlag == 0 && srcCull.colorLabel.isEmpty())) {
            return false;
        }
    }

    const QJsonObject existingDst = dstMarks.value(toIdentity.path).toObject();
    if (recordMatches(existingDst, toIdentity)) {
        return false;
    }

    QJsonObject copied = srcRecord;
    copied.insert(kIdentity, identityToJson(toIdentity));
    dstMarks.insert(toIdentity.path, copied);
    if (!dstRoot.contains(QStringLiteral("version"))) dstRoot.insert(QStringLiteral("version"), 1);
    dstRoot.insert(QStringLiteral("folder"), toFolder);
    dstRoot.insert(kMarks, dstMarks);
    return saveObject(dstPath, dstRoot);
}

bool PhotoMarkStore::refreshMarkIdentityIfPresent(const QString& photoPath) const {
    if (dataDir_.isEmpty()) {
        return false;
    }
    const PosixFileIdentity toIdentity = readPosixFileIdentity(photoPath);
    if (!toIdentity.valid) {
        return false;
    }
    const QString folder = QFileInfo(toIdentity.path).path();
    const QString path = folderFilePath(folder);
    if (!QFileInfo::exists(path)) {
        return false;
    }
    QLockFile lock(path + QStringLiteral(".lock"));
    lock.setStaleLockTime(300000);
    if (!lock.tryLock(10000)) {
        return false;
    }
    QJsonObject root;
    if (!loadObject(path, root)) {
        return false;
    }
    QJsonObject marks = root.value(kMarks).toObject();
    QJsonObject existing = marks.value(toIdentity.path).toObject();
    if (existing.isEmpty() || recordMatches(existing, toIdentity)) {
        return false;
    }
    existing.insert(kIdentity, identityToJson(toIdentity));
    marks.insert(toIdentity.path, existing);
    if (!root.contains(QStringLiteral("version"))) root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("folder"), folder);
    root.insert(kMarks, marks);
    return saveObject(path, root);
}

}  // namespace rawlab
