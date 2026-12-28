#pragma once

#include "Tether/CameraImportStore.h"

#include <QCryptographicHash>

#include <sys/wait.h>
#include <unistd.h>

// 另一个进程把内存拍摄写完、还没来得及改名就崩溃了。
inline void crashWhileStoring(const rawlab::CameraImportStore::Locations& locations, const QByteArray& bytes) {
    using namespace rawlab;
    const pid_t child = ::fork();
    if (child == 0) {
        CameraImportStore store(locations);
        CameraError error;
        const QString sha256 = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        auto* transfer = store.begin(QStringLiteral("camera"),
            MemoryCapture{QStringLiteral("/"), QStringLiteral("capt0000.arw"), quint64(bytes.size()), sha256}, &error).release();
        transfer->write(bytes.constData(), static_cast<size_t>(bytes.size()));
        ::_exit(0);
    }
    ::waitpid(child, nullptr, 0);
}
