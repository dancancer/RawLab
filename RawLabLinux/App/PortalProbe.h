#pragma once

#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>

namespace rawlab {

// Qt 的 portal 主题在构造 QGuiApplication 时同步等待 Settings.ReadAll，服务没有响应就要卡 25 秒。
// 这里先用短超时发同一个调用。换成更轻的查询不行：卡住的可能是 portal 背后只在 ReadAll 里用到的桌面组件。
// 只有超时才算没有响应，其他错误（例如没有这个服务）Qt 自己也会立刻得到。
inline bool portalAnswersInTime(int timeoutMs = 3000) {
    // 用私有连接：在 QGuiApplication 之前创建共享的 sessionBus() 会改变它之后分发消息的方式。
    const QString name = QStringLiteral("rawlab-portal-probe");
    QDBusError::ErrorType error = QDBusError::NoError;
    {
        const QDBusConnection bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, name);
        QDBusMessage ask = QDBusMessage::createMethodCall(
            QStringLiteral("org.freedesktop.portal.Desktop"), QStringLiteral("/org/freedesktop/portal/desktop"),
            QStringLiteral("org.freedesktop.portal.Settings"), QStringLiteral("ReadAll"));
        ask << QStringList{QStringLiteral("org.freedesktop.appearance")};
        error = QDBusError(bus.call(ask, QDBus::Block, timeoutMs)).type();
    }
    QDBusConnection::disconnectFromBus(name);
    return error != QDBusError::NoReply && error != QDBusError::Timeout && error != QDBusError::TimedOut;
}

}  // namespace rawlab
