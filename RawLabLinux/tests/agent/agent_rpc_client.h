#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickItem>
#include <QString>

#include <chrono>
#include <cstddef>
#include <cstring>
#include <future>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

// 像外部 Agent 那样经 Unix 套接字调用窗口，供各个接管测试共用。
inline QString repoRootPath() {
    return QDir::cleanPath(QString::fromUtf8(RAWLAB_SOURCE_ROOT));
}

inline QString fixtureDngPath() {
    return QDir(repoRootPath()).filePath(QStringLiteral("lutools/tests/fixtures/bayer-demosaic.dng"));
}

inline QJsonObject sendUdsRpc(
    const QString& socketPath,
    const QString& token,
    const QString& method,
    QJsonObject params = {},
    int reqId = 1,
    bool includeAuth = true
) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return {};
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    const QByteArray sockUtf8 = socketPath.toUtf8();
    if (static_cast<size_t>(sockUtf8.size()) >= sizeof(addr.sun_path)) {
        ::close(fd);
        return {};
    }
    std::memcpy(addr.sun_path, sockUtf8.constData(), static_cast<size_t>(sockUtf8.size()));
    const socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + sockUtf8.size() + 1u);
    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0) {
        ::close(fd);
        return {};
    }

    if (includeAuth) {
        QJsonObject auth;
        auth.insert(QStringLiteral("token"), token);
        params.insert(QStringLiteral("_auth"), auth);
    }
    QJsonObject req;
    req.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    req.insert(QStringLiteral("id"), reqId);
    req.insert(QStringLiteral("method"), method);
    req.insert(QStringLiteral("params"), params);
    QByteArray line = QJsonDocument(req).toJson(QJsonDocument::Compact);
    line.append('\n');

    qsizetype sent = 0;
    while (sent < line.size()) {
        const ssize_t n = ::send(fd, line.constData() + sent, static_cast<size_t>(line.size() - sent), MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += static_cast<qsizetype>(n);
    }

    QByteArray resp;
    char buf[8192];
    while (!resp.contains('\n')) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, static_cast<qsizetype>(n));
    }
    ::close(fd);
    const qsizetype nl = resp.indexOf('\n');
    const QByteArray payload = (nl >= 0) ? resp.left(nl) : resp;
    return QJsonDocument::fromJson(payload).object();
}

inline QJsonObject callRpcPumpingEvents(
    const QString& socketPath,
    const QString& token,
    const QString& method,
    const QJsonObject& params = {},
    int reqId = 1,
    bool includeAuth = true
) {
    auto fut = std::async(std::launch::async, [=] {
        return sendUdsRpc(socketPath, token, method, params, reqId, includeAuth);
    });
    while (fut.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return fut.get();
}

inline bool hasCjkChars(const QString& text) {
    for (const QChar ch : text) {
        const ushort u = ch.unicode();
        if ((u >= 0x4E00 && u <= 0x9FFF) || (u >= 0x3400 && u <= 0x4DBF) || (u >= 0x3000 && u <= 0x303F)) {
            return true;
        }
    }
    return false;
}

inline QQuickItem* findVisibleItem(QQuickItem* root, const QString& name) {
    if (root == nullptr || !root->isVisible()) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* found = findVisibleItem(child, name)) return found;
    }
    return nullptr;
}
