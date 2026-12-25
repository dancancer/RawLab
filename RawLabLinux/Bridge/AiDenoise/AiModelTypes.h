#pragma once

#include "sony2fuji_c.h"

#include <QByteArray>
#include <QString>
#include <QUrl>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rawlab {

struct AiModelEntry {
    std::string path;
    bool directory = false;
    uint64_t bytes = 0u;
};

struct AiModelDescriptor {
    QUrl url;
    QString archiveName;
    QString archiveSha256;
    QString manifestSha256;
    uint64_t archiveBytes = 0u;
    uint64_t unpackedBytes = 0u;
    std::vector<AiModelEntry> entries;
    QByteArray json;  // 核心归一化后的描述符原文，校验类 C ABI 直接使用
};

enum class AiModelErrorCode {
    InvalidCatalog,
    InsecureUrl,
    NetworkUnavailable,
    NetworkTimeout,
    HttpStatus,
    InsufficientDiskSpace,
    DiskFull,
    ArchiveSizeMismatch,
    ArchiveDigestMismatch,
    UnsafeArchive,
    PackageVerificationFailed,
    Cancelled,
    FileSystem,
    RemoveFailed
};

struct AiModelError {
    AiModelErrorCode code = AiModelErrorCode::FileSystem;
    QString detail;
    int httpStatus = 0;
    uint64_t requiredBytes = 0u;
};

// 空值表示成功。
using AiModelResult = std::optional<AiModelError>;

inline AiModelResult aiModelFailure(AiModelErrorCode code, const QString& detail = {}) {
    AiModelError error;
    error.code = code;
    error.detail = detail;
    return error;
}

class CoreBlob {
public:
    CoreBlob() = default;
    ~CoreBlob() { sony2fuji_release_blob(&blob_); }
    CoreBlob(const CoreBlob&) = delete;
    CoreBlob& operator=(const CoreBlob&) = delete;

    sony2fuji_blob* out() noexcept { return &blob_; }
    QByteArray bytes() const {
        return blob_.data != nullptr
            ? QByteArray(static_cast<const char*>(blob_.data), static_cast<qsizetype>(blob_.size_bytes))
            : QByteArray();
    }

private:
    sony2fuji_blob blob_{};
};

}  // namespace rawlab
