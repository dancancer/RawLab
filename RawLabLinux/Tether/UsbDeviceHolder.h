#pragma once

#include "CameraTypes.h"

namespace rawlab {

// "usb:001,007" 对应 /dev/bus/usb/001/007；不是 USB 端口时返回空串。
QString usbDeviceNode(const QString& portPath);

// 找出打开着该设备节点的其他进程。只能看到当前用户自己的进程，查不到时返回 Kind::Unknown。
CameraDeviceHolder findUsbDeviceHolder(const QString& deviceNode, const QString& procRoot = QStringLiteral("/proc"));

}  // namespace rawlab
