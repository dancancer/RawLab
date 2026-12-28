#include "UsbDeviceHolder.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

#include <unistd.h>

namespace rawlab {

QString usbDeviceNode(const QString& portPath) {
    const QStringList numbers = portPath.startsWith(QLatin1String("usb:"))
        ? portPath.mid(4).split(QLatin1Char(',')) : QStringList();
    return numbers.size() == 2 ? QStringLiteral("/dev/bus/usb/%1/%2").arg(numbers[0], numbers[1]) : QString();
}

CameraDeviceHolder findUsbDeviceHolder(const QString& deviceNode, const QString& procRoot) {
    if (deviceNode.isEmpty()) return {};
    const qint64 self = ::getpid();
    const QDir proc(procRoot);
    for (const QString& pid : proc.entryList({QStringLiteral("[0-9]*")}, QDir::Dirs)) {
        if (pid.toLongLong() == self) continue;
        const QDir process(proc.filePath(pid));
        const QFileInfoList handles = QDir(process.filePath(QStringLiteral("fd"))).entryInfoList(QDir::Files | QDir::System | QDir::NoDotAndDotDot);
        for (const QFileInfo& handle : handles) {
            if (QFile::symLinkTarget(handle.filePath()) != deviceNode) continue;
            QFile comm(process.filePath(QStringLiteral("comm")));
            CameraDeviceHolder holder;
            if (comm.open(QIODevice::ReadOnly)) holder.processName = QString::fromUtf8(comm.readAll()).trimmed();
            holder.pid = pid.toLongLong();
            // comm 最多 15 个字符：gvfsd-gphoto2、gvfs-gphoto2-vo（卷监视器）、kioslave5 / kioworker。
            holder.kind = holder.processName.startsWith(QLatin1String("gvfs")) ? CameraDeviceHolder::Kind::Gvfs
                : holder.processName.startsWith(QLatin1String("kio")) ? CameraDeviceHolder::Kind::KioKamera
                : CameraDeviceHolder::Kind::OtherProgram;
            return holder;
        }
    }
    return {};
}

}  // namespace rawlab
