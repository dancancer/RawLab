#pragma once

#include <QJsonObject>
#include <QString>
#include <QVariant>

#include <cmath>
#include <cstdint>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>

namespace rawlab {

inline constexpr int64_t kAppleReferenceEpochOffset = 978307200LL;

// 照片身份：真实路径，加上大小和修改时间。编辑记录与标记共用，照片被移动或替换后两者一起失效。
struct PosixFileIdentity {
    QString path;
    qint64 size = 0;
    double modifiedCf = 0.0;
    quint64 fileNumber = 0u;
    bool valid = false;
};

inline PosixFileIdentity readPosixFileIdentity(const QString& rawPath) {
    PosixFileIdentity out;
    const QByteArray utf8 = rawPath.toUtf8();
    char resolved[PATH_MAX];
    if (::realpath(utf8.constData(), resolved) == nullptr) return out;
    struct stat st {};
    if (::stat(resolved, &st) != 0 || !S_ISREG(st.st_mode)) return out;
    out.path = QString::fromUtf8(resolved);
    out.size = static_cast<qint64>(st.st_size);
    out.modifiedCf = static_cast<double>(static_cast<int64_t>(st.st_mtim.tv_sec) - kAppleReferenceEpochOffset) +
                     (static_cast<double>(st.st_mtim.tv_nsec) / 1e9);
    out.fileNumber = static_cast<quint64>(st.st_ino);
    out.valid = true;
    return out;
}

inline QJsonObject identityToJson(const PosixFileIdentity& id) {
    QJsonObject obj;
    obj.insert(QStringLiteral("fileNumber"), static_cast<qint64>(id.fileNumber));
    obj.insert(QStringLiteral("modified"), id.modifiedCf);
    obj.insert(QStringLiteral("path"), id.path);
    obj.insert(QStringLiteral("size"), id.size);
    return obj;
}

// 不比文件号：exFAT/FAT 存储卡每次插上、照片从备份恢复后它都会变，照片其实没换。
inline bool sameFileIdentity(const QJsonObject& stored, const PosixFileIdentity& current) {
    if (!current.valid || stored.isEmpty()) return true;
    if (stored.contains(QStringLiteral("size")) &&
        stored.value(QStringLiteral("size")).toVariant().toLongLong() != current.size) return false;
    if (stored.contains(QStringLiteral("modified")) &&
        std::abs(stored.value(QStringLiteral("modified")).toDouble(current.modifiedCf) - current.modifiedCf) > 1.0) return false;
    return true;
}

}  // namespace rawlab
