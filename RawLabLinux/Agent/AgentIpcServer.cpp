#include "AgentIpcServer.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QPointer>
#include <QRandomGenerator>
#include <QUuid>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace rawlab {

namespace {

QString expandUserTilde(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed == QStringLiteral("~")) return QDir::homePath();
    if (trimmed.startsWith(QStringLiteral("~/"))) return QDir(QDir::homePath()).filePath(trimmed.mid(2));
    return trimmed;
}

bool extractPidFromSocketName(const QString& name, qint64& outPid) {
    QString rest;
    if (name.startsWith(QStringLiteral("rawlab-agent-v1-")) && name.endsWith(QStringLiteral(".sock"))) {
        rest = name.mid(16);
    } else if (name.startsWith(QStringLiteral("rl-")) && name.endsWith(QStringLiteral(".sock"))) {
        rest = name.mid(3);
    } else {
        return false;
    }
    const qsizetype dash = rest.indexOf(QLatin1Char('-'));
    if (dash <= 0) return false;
    bool ok = false;
    const qint64 pid = rest.left(dash).toLongLong(&ok);
    if (!ok || pid <= 0) return false;
    outPid = pid;
    return true;
}

}  // namespace

AgentIpcServer::AgentIpcServer(QObject* parent) : QObject(parent) {}

AgentIpcServer::~AgentIpcServer() {
    stop();
}

QString AgentIpcServer::defaultIpcDir(const QString& overrideDir) {
    const QString cleanOverride = overrideDir.trimmed();
    if (!cleanOverride.isEmpty()) {
        return QDir::cleanPath(QFileInfo(expandUserTilde(cleanOverride)).absoluteFilePath());
    }
    if (const char* envDir = std::getenv("RAWLAB_AGENT_IPC_DIR"); envDir != nullptr) {
        const QString trimmed = QString::fromUtf8(envDir).trimmed();
        if (!trimmed.isEmpty()) {
            return QDir::cleanPath(QFileInfo(expandUserTilde(trimmed)).absoluteFilePath());
        }
    }
    if (const char* xdgData = std::getenv("XDG_DATA_HOME"); xdgData != nullptr) {
        const QString trimmed = QString::fromUtf8(xdgData).trimmed();
        if (!trimmed.isEmpty() && QDir::isAbsolutePath(trimmed)) {
            return QDir::cleanPath(QDir(trimmed).filePath(QStringLiteral("RawLab/Agent")));
        }
    }
    return QDir::cleanPath(QDir::home().filePath(QStringLiteral(".local/share/RawLab/Agent")));
}

QString AgentIpcServer::generateWindowId() {
    if (const char* envWin = std::getenv("RAWLAB_AGENT_WINDOW_ID"); envWin != nullptr && *envWin != '\0') {
        const QString cand = QString::fromUtf8(envWin).trimmed();
        if (isValidWindowId(cand)) return cand;
    }
    const quint32 r = QRandomGenerator::system()->generate();
    return QStringLiteral("win-%1").arg(r, 8, 16, QLatin1Char('0'));
}

QString AgentIpcServer::generateBearerToken() {
    QByteArray raw(32, Qt::Uninitialized);
    auto* rng = QRandomGenerator::system();
    for (int i = 0; i < raw.size(); i += 4) {
        const quint32 v = rng->generate();
        std::memcpy(raw.data() + i, &v, 4);
    }
    return QString::fromLatin1(raw.toHex());
}

bool AgentIpcServer::timingSafeEqual(const QByteArray& a, const QByteArray& b) noexcept {
    if (a.isEmpty() || a.size() != b.size()) return false;
    volatile unsigned char diff = 0u;
    for (qsizetype i = 0; i < a.size(); ++i) {
        diff = static_cast<unsigned char>(
            diff | (static_cast<unsigned char>(a.at(i)) ^ static_cast<unsigned char>(b.at(i)))
        );
    }
    return diff == 0u;
}

bool AgentIpcServer::isValidWindowId(const QString& windowId) {
    if (windowId.isEmpty() || windowId.size() > 64 || windowId.trimmed() != windowId) return false;
    if (windowId == QStringLiteral(".") || windowId == QStringLiteral("..") || windowId.contains(QStringLiteral(".."))) {
        return false;
    }
    for (const QChar ch : windowId) {
        if (ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QChar('\0') ||
            ch.isSpace() || ch.unicode() < 32) {
            return false;
        }
    }
    return true;
}

void AgentIpcServer::setRpcDispatcher(RpcDispatchFn dispatcher) {
    dispatcher_ = std::move(dispatcher);
}

bool AgentIpcServer::readRegularJsonFile(const QString& path, QJsonObject& outObj) {
    outObj = QJsonObject{};
    const QByteArray utf8 = path.toUtf8();
    const int fd = ::open(utf8.constData(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 256 * 1024) {
        ::close(fd);
        return false;
    }
    QByteArray data;
    data.reserve(static_cast<qsizetype>(st.st_size));
    char buf[4096];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            data.append(buf, static_cast<qsizetype>(n));
            if (data.size() > 256 * 1024) {
                ::close(fd);
                return false;
            }
            continue;
        }
        if (n == 0) break;
        if (errno == EINTR) continue;
        ::close(fd);
        return false;
    }
    ::close(fd);
    const QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) return false;
    outObj = doc.object();
    return true;
}

bool AgentIpcServer::ensureSecureDirectory(const QString& dirPath, QString* errorOut) {
    const QByteArray utf8 = dirPath.toUtf8();
    int dirFd = ::open(utf8.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dirFd < 0 && errno == ENOENT) {
        const QFileInfo fi(dirPath);
        if (!QDir().mkpath(fi.path())) {
            if (errorOut) *errorOut = QStringLiteral("Failed to create parent IPC directory");
            return false;
        }
        if (::mkdir(utf8.constData(), 0700) != 0 && errno != EEXIST) {
            if (errorOut) *errorOut = QStringLiteral("Failed to create IPC directory: %1").arg(dirPath);
            return false;
        }
        dirFd = ::open(utf8.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    }
    if (dirFd < 0) {
        if (errorOut) *errorOut = QStringLiteral("IPC directory path is missing, symlinked, or inaccessible");
        return false;
    }
    struct stat st {};
    const bool valid = (::fstat(dirFd, &st) == 0) && S_ISDIR(st.st_mode) && (st.st_uid == ::getuid());
    const bool chmodOk = valid && (::fchmod(dirFd, 0700) == 0);
    ::close(dirFd);
    if (!valid) {
        if (errorOut) *errorOut = QStringLiteral("IPC directory failed ownership/directory verification");
        return false;
    }
    if (!chmodOk) {
        if (errorOut) *errorOut = QStringLiteral("Failed to enforce 0700 on IPC directory");
        return false;
    }
    return true;
}

bool AgentIpcServer::isProcessAlive(qint64 pid) noexcept {
    if (pid <= 0 || pid > static_cast<qint64>(std::numeric_limits<pid_t>::max())) return false;
    if (::kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno == EPERM;
}

void AgentIpcServer::sweepStaleFiles() {
    const QString canonicalDir = QDir(directoryPath_).canonicalPath();
    if (canonicalDir.isEmpty()) return;
    DIR* dir = ::opendir(canonicalDir.toUtf8().constData());
    if (dir == nullptr) return;

    while (struct dirent* ent = ::readdir(dir)) {
        const QString name = QString::fromUtf8(ent->d_name);
        if (name == QStringLiteral(".") || name == QStringLiteral("..")) continue;
        const QString fullPath = QDir(canonicalDir).filePath(name);
        const QByteArray fullUtf8 = fullPath.toUtf8();
        struct stat st {};
        if (::lstat(fullUtf8.constData(), &st) != 0 || S_ISLNK(st.st_mode)) continue;

        const bool isDisc = (name.startsWith(QStringLiteral("window-")) && name.endsWith(QStringLiteral(".json"))) ||
                            name == QStringLiteral("active.json") ||
                            name == QStringLiteral("ipc-active.json");
        if (isDisc && S_ISREG(st.st_mode)) {
            QJsonObject obj;
            if (!readRegularJsonFile(fullPath, obj)) continue;
            const qint64 pid = obj.value(QStringLiteral("pid")).toVariant().toLongLong();
            if (isProcessAlive(pid)) continue;
            ::unlink(fullUtf8.constData());
            const QString ep = obj.value(QStringLiteral("endpoint")).toString();
            const QFileInfo epInfo(ep);
            if (!ep.isEmpty() && epInfo.fileName().endsWith(QStringLiteral(".sock")) &&
                epInfo.dir().canonicalPath() == canonicalDir) {
                const QString safeSock = QDir(canonicalDir).filePath(epInfo.fileName());
                const QByteArray safeSockUtf8 = safeSock.toUtf8();
                struct stat sockSt {};
                if (::lstat(safeSockUtf8.constData(), &sockSt) == 0 && S_ISSOCK(sockSt.st_mode)) {
                    ::unlink(safeSockUtf8.constData());
                }
            }
            continue;
        }
        qint64 sockPid = 0;
        if (S_ISSOCK(st.st_mode) && extractPidFromSocketName(name, sockPid) && !isProcessAlive(sockPid)) {
            ::unlink(fullUtf8.constData());
        }
    }
    ::closedir(dir);
}

bool AgentIpcServer::writeAtomicSecureFile(const QByteArray& data, const QString& destPath, QString* errorOut) {
    const QFileInfo destInfo(destPath);
    const QString tmpPath = destInfo.dir().filePath(
        QStringLiteral(".%1.tmp.%2").arg(destInfo.fileName(), QUuid::createUuid().toString(QUuid::Id128))
    );
    const QByteArray tmpUtf8 = tmpPath.toUtf8();
    const QByteArray destUtf8 = destPath.toUtf8();

    const int fd = ::open(tmpUtf8.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create temp IPC discovery file");
        return false;
    }

    qsizetype written = 0;
    while (written < data.size()) {
        const ssize_t n = ::write(fd, data.constData() + written, static_cast<size_t>(data.size() - written));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            ::unlink(tmpUtf8.constData());
            if (errorOut) *errorOut = QStringLiteral("Failed writing IPC discovery file");
            return false;
        }
        written += static_cast<qsizetype>(n);
    }
    (void)::fchmod(fd, 0600);
    ::close(fd);

    if (::rename(tmpUtf8.constData(), destUtf8.constData()) != 0) {
        ::unlink(tmpUtf8.constData());
        if (errorOut) *errorOut = QStringLiteral("Failed atomically renaming IPC discovery file");
        return false;
    }
    return true;
}

bool AgentIpcServer::writeDiscoveryFiles(bool markActive, QString* errorOut) {
    AgentDiscoveryRecord rec;
    rec.version = 1;
    rec.pid = static_cast<qint64>(::getpid());
    rec.endpoint = socketPath_;
    rec.token = bearerToken_;
    rec.windowId = windowId_;
    rec.activePhotoPath = activePhotoPath_;
    rec.hasActivePhotoPath = !activePhotoPath_.isEmpty();
    rec.startedAtMs = startedAtMs_;

    const QByteArray bytes = QJsonDocument(rec.toJson()).toJson(QJsonDocument::Compact);
    if (!writeAtomicSecureFile(bytes, discoveryFilePath_, errorOut)) return false;
    if (markActive && !writeAtomicSecureFile(bytes, activeFilePath_, errorOut)) return false;
    return true;
}

bool AgentIpcServer::start(
    const QString& windowId,
    const QString& ipcDirOverride,
    const QString& activePhotoPath,
    bool markAsActive,
    QString* errorOut
) {
    stop();
    const QString resolvedWinId = isValidWindowId(windowId) ? windowId : generateWindowId();
    const QString dirPath = defaultIpcDir(ipcDirOverride);
    if (!ensureSecureDirectory(dirPath, errorOut)) return false;

    directoryPath_ = dirPath;
    sweepStaleFiles();

    const qint64 pid = static_cast<qint64>(::getpid());
    const QString preferredSock = QDir(dirPath).filePath(
        QStringLiteral("rawlab-agent-v1-%1-%2.sock").arg(pid).arg(resolvedWinId)
    );
    struct sockaddr_un addr {};
    const size_t maxSunLen = sizeof(addr.sun_path) - 1u;
    const QString candidateSock = (static_cast<size_t>(preferredSock.toUtf8().size()) <= maxSunLen)
        ? preferredSock
        : QDir(dirPath).filePath(QStringLiteral("rl-%1-%2.sock").arg(pid).arg(resolvedWinId));
    const QByteArray sockUtf8 = candidateSock.toUtf8();
    if (static_cast<size_t>(sockUtf8.size()) > maxSunLen) {
        if (errorOut) *errorOut = QStringLiteral("Unix domain socket path exceeds sun_path limit");
        return false;
    }

    ::unlink(sockUtf8.constData());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create AF_UNIX socket");
        return false;
    }

    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, sockUtf8.constData(), static_cast<size_t>(sockUtf8.size()));
    const socklen_t addrLen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + sockUtf8.size() + 1u);

    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), addrLen) != 0) {
        const int err = errno;
        ::close(fd);
        if (errorOut) *errorOut = QStringLiteral("Failed to bind Unix socket (errno=%1)").arg(err);
        return false;
    }
    if (::chmod(sockUtf8.constData(), 0600) != 0 || ::listen(fd, 16) != 0) {
        const int err = errno;
        ::close(fd);
        ::unlink(sockUtf8.constData());
        if (errorOut) *errorOut = QStringLiteral("Failed to chmod/listen Unix socket (errno=%1)").arg(err);
        return false;
    }

    listenFd_ = fd;
    windowId_ = resolvedWinId;
    socketPath_ = candidateSock;
    discoveryFilePath_ = QDir(dirPath).filePath(QStringLiteral("window-%1.json").arg(windowId_));
    activeFilePath_ = QDir(dirPath).filePath(QStringLiteral("active.json"));
    activePhotoPath_ = activePhotoPath;
    startedAtMs_ = QDateTime::currentMSecsSinceEpoch();
    bearerToken_ = generateBearerToken();

    if (!writeDiscoveryFiles(markAsActive, errorOut)) {
        stop();
        return false;
    }

    listenNotifier_ = std::make_unique<QSocketNotifier>(listenFd_, QSocketNotifier::Read, this);
    connect(listenNotifier_.get(), &QSocketNotifier::activated, this, &AgentIpcServer::onIncomingConnection);
    return true;
}

void AgentIpcServer::stop() {
    listenNotifier_.reset();
    for (auto& kv : clients_) {
        if (kv.second) {
            kv.second->readNotifier.reset();
            kv.second->writeNotifier.reset();
            if (kv.second->fd >= 0) {
                ::close(kv.second->fd);
                kv.second->fd = -1;
            }
        }
    }
    clients_.clear();

    if (listenFd_ >= 0) {
        ::shutdown(listenFd_, SHUT_RDWR);
        ::close(listenFd_);
        listenFd_ = -1;
    }
    if (!socketPath_.isEmpty()) ::unlink(socketPath_.toUtf8().constData());
    if (!discoveryFilePath_.isEmpty()) ::unlink(discoveryFilePath_.toUtf8().constData());
    if (!activeFilePath_.isEmpty() && !bearerToken_.isEmpty()) {
        QJsonObject activeObj;
        if (readRegularJsonFile(activeFilePath_, activeObj) &&
            activeObj.value(QStringLiteral("window_id")).toString() == windowId_ &&
            activeObj.value(QStringLiteral("pid")).toVariant().toLongLong() == static_cast<qint64>(::getpid()) &&
            timingSafeEqual(activeObj.value(QStringLiteral("token")).toString().toUtf8(), bearerToken_.toUtf8())) {
            ::unlink(activeFilePath_.toUtf8().constData());
        }
    }
    socketPath_.clear();
    discoveryFilePath_.clear();
    activeFilePath_.clear();
    bearerToken_.clear();
}

void AgentIpcServer::updateActivePhotoPath(const QString& photoPath, bool markActive) {
    activePhotoPath_ = photoPath;
    if (!isRunning()) return;
    (void)writeDiscoveryFiles(markActive, nullptr);
}

void AgentIpcServer::markWindowActive() {
    if (!isRunning()) return;
    (void)writeDiscoveryFiles(true, nullptr);
}

void AgentIpcServer::onIncomingConnection() {
    while (listenFd_ >= 0) {
        const int clientFd = ::accept4(listenFd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (clientFd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        const uint64_t connId = nextConnId_++;
        auto conn = std::make_unique<ClientConnection>();
        conn->fd = clientFd;
        conn->connId = connId;
        conn->readNotifier = std::make_unique<QSocketNotifier>(clientFd, QSocketNotifier::Read, this);
        connect(conn->readNotifier.get(), &QSocketNotifier::activated, this, [this, connId] {
            onClientReadable(connId);
        });
        conn->writeNotifier = std::make_unique<QSocketNotifier>(clientFd, QSocketNotifier::Write, this);
        conn->writeNotifier->setEnabled(false);
        connect(conn->writeNotifier.get(), &QSocketNotifier::activated, this, [this, connId] {
            onClientWritable(connId);
        });
        clients_.emplace(connId, std::move(conn));
    }
}

void AgentIpcServer::onClientReadable(uint64_t connId) {
    auto it = clients_.find(connId);
    if (it == clients_.end() || !it->second) return;
    ClientConnection& conn = *it->second;

    char buf[16384];
    while (true) {
        const ssize_t n = ::read(conn.fd, buf, sizeof(buf));
        if (n > 0) {
            conn.readBuffer.append(buf, static_cast<qsizetype>(n));
            if (static_cast<size_t>(conn.readBuffer.size()) > kMaxFrameBytes) {
                const AgentRpcException ex(AgentRpcErrorCode::InvalidRequest, QStringLiteral("Request frame exceeds max_frame_bytes"));
                const QJsonObject errObj = ex.toErrorObject(windowId_);
                conn.peerClosed = true;
                if (conn.readNotifier) conn.readNotifier->setEnabled(false);
                conn.readBuffer.clear();
                sendJsonResponse(connId, QJsonValue(QJsonValue::Null), nullptr, &errObj);
                maybeCloseDrainedClient(connId);
                return;
            }
            continue;
        }
        if (n == 0) {
            conn.peerClosed = true;
            if (conn.readNotifier) conn.readNotifier->setEnabled(false);
            break;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        closeClient(connId);
        return;
    }

    processNextLines(connId);
    maybeCloseDrainedClient(connId);
}

void AgentIpcServer::processNextLines(uint64_t connId) {
    auto it = clients_.find(connId);
    if (it == clients_.end() || !it->second) return;
    if (it->second->dispatching) return;

    it->second->dispatching = true;
    while (true) {
        auto cur = clients_.find(connId);
        if (cur == clients_.end() || !cur->second) return;
        ClientConnection& conn = *cur->second;
        if (conn.inFlight) break;
        const qsizetype nlIdx = conn.readBuffer.indexOf('\n');
        if (nlIdx < 0) {
            if (conn.peerClosed && !conn.readBuffer.isEmpty()) {
                const QByteArray trailing = conn.readBuffer.trimmed();
                conn.readBuffer.clear();
                if (!trailing.isEmpty()) {
                    const QJsonObject errObj = AgentRpcException(
                        AgentRpcErrorCode::InvalidRequest,
                        QStringLiteral("Unterminated JSON-RPC frame before EOF")
                    ).toErrorObject(windowId_);
                    sendJsonResponse(connId, QJsonValue(QJsonValue::Null), nullptr, &errObj);
                }
            }
            break;
        }
        const QByteArray line = conn.readBuffer.left(nlIdx).trimmed();
        conn.readBuffer.remove(0, nlIdx + 1);
        if (line.isEmpty()) continue;
        dispatchFrameLine(connId, line);
    }
    auto endIt = clients_.find(connId);
    if (endIt != clients_.end() && endIt->second) {
        endIt->second->dispatching = false;
    }
}

void AgentIpcServer::dispatchFrameLine(uint64_t connId, const QByteArray& line) {
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        const QJsonObject errObj = AgentRpcException(AgentRpcErrorCode::InvalidRequest, QStringLiteral("Invalid JSON-RPC request")).toErrorObject(windowId_);
        sendJsonResponse(connId, QJsonValue(QJsonValue::Null), nullptr, &errObj);
        return;
    }

    const QJsonObject root = doc.object();
    const QJsonValue reqId = root.contains(QStringLiteral("id")) ? root.value(QStringLiteral("id")) : QJsonValue(QJsonValue::Null);
    const QString method = root.value(QStringLiteral("method")).toString();
    if (root.value(QStringLiteral("jsonrpc")).toString() != QStringLiteral("2.0") || method.isEmpty()) {
        const QJsonObject errObj = AgentRpcException(AgentRpcErrorCode::InvalidRequest, QStringLiteral("Malformed JSON-RPC 2.0 envelope")).toErrorObject(windowId_);
        sendJsonResponse(connId, reqId, nullptr, &errObj);
        return;
    }

    QJsonObject params = root.value(QStringLiteral("params")).isObject()
        ? root.value(QStringLiteral("params")).toObject() : QJsonObject{};
    const QString providedToken = params.value(QStringLiteral("_auth")).toObject().value(QStringLiteral("token")).toString();
    if (!timingSafeEqual(providedToken.toUtf8(), bearerToken_.toUtf8())) {
        const QJsonObject errObj = AgentRpcException(AgentRpcErrorCode::PermissionDenied, QStringLiteral("Invalid or missing IPC bearer token")).toErrorObject(windowId_);
        sendJsonResponse(connId, reqId, nullptr, &errObj);
        return;
    }
    params.remove(QStringLiteral("_auth"));

    const QString requestedWin = params.value(QStringLiteral("window_id")).toString();
    if (!requestedWin.isEmpty() && requestedWin != windowId_) {
        QJsonObject data;
        data.insert(QStringLiteral("reason"), QStringLiteral("window_not_found"));
        data.insert(QStringLiteral("window_id"), requestedWin);
        const QJsonObject errObj = AgentRpcException(AgentRpcErrorCode::WindowNotFound, QStringLiteral("Window '%1' not found").arg(requestedWin), data).toErrorObject(requestedWin);
        sendJsonResponse(connId, reqId, nullptr, &errObj);
        return;
    }

    if (!dispatcher_) {
        const QJsonObject errObj = AgentRpcException(AgentRpcErrorCode::InternalError, QStringLiteral("Window RPC dispatcher unavailable")).toErrorObject(windowId_);
        sendJsonResponse(connId, reqId, nullptr, &errObj);
        return;
    }

    auto it = clients_.find(connId);
    if (it == clients_.end() || !it->second) return;
    it->second->inFlight = true;

    QPointer<AgentIpcServer> self(this);
    dispatcher_(method, params, [self, connId, reqId](const QJsonObject& resultObj, const QJsonObject* errorObj) {
        if (!self) return;
        auto cit = self->clients_.find(connId);
        if (cit == self->clients_.end() || !cit->second) return;
        cit->second->inFlight = false;
        const bool wasDispatching = cit->second->dispatching;
        self->sendJsonResponse(connId, reqId, errorObj ? nullptr : &resultObj, errorObj);
        if (!wasDispatching) {
            self->processNextLines(connId);
            self->maybeCloseDrainedClient(connId);
        }
    });
}

void AgentIpcServer::sendJsonResponse(
    uint64_t connId,
    const QJsonValue& reqId,
    const QJsonObject* resultObj,
    const QJsonObject* errorObj
) {
    QJsonObject resp;
    resp.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    resp.insert(QStringLiteral("id"), reqId);
    if (errorObj != nullptr) {
        resp.insert(QStringLiteral("error"), *errorObj);
    } else {
        resp.insert(QStringLiteral("result"), resultObj ? *resultObj : QJsonObject{});
    }
    QByteArray line = QJsonDocument(resp).toJson(QJsonDocument::Compact);
    line.append('\n');
    enqueueWrite(connId, line);
}

void AgentIpcServer::enqueueWrite(uint64_t connId, const QByteArray& framedLine) {
    auto it = clients_.find(connId);
    if (it == clients_.end() || !it->second || it->second->fd < 0) return;
    ClientConnection& conn = *it->second;
    if (static_cast<size_t>(conn.writeBuffer.size() + framedLine.size()) > kMaxWriteBufferBytes) {
        closeClient(connId);
        return;
    }
    conn.writeBuffer.append(framedLine);
    onClientWritable(connId);
}

void AgentIpcServer::onClientWritable(uint64_t connId) {
    auto it = clients_.find(connId);
    if (it == clients_.end() || !it->second || it->second->fd < 0) return;
    ClientConnection& conn = *it->second;

    while (!conn.writeBuffer.isEmpty()) {
        const ssize_t n = ::send(
            conn.fd,
            conn.writeBuffer.constData(),
            static_cast<size_t>(conn.writeBuffer.size()),
            MSG_NOSIGNAL
        );
        if (n > 0) {
            conn.writeBuffer.remove(0, static_cast<qsizetype>(n));
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (conn.writeNotifier) conn.writeNotifier->setEnabled(true);
            return;
        }
        closeClient(connId);
        return;
    }
    if (conn.writeNotifier) conn.writeNotifier->setEnabled(false);
    maybeCloseDrainedClient(connId);
}

void AgentIpcServer::maybeCloseDrainedClient(uint64_t connId) {
    auto it = clients_.find(connId);
    if (it == clients_.end() || !it->second) return;
    const ClientConnection& conn = *it->second;
    if (conn.peerClosed && !conn.inFlight && conn.readBuffer.isEmpty() && conn.writeBuffer.isEmpty()) {
        closeClient(connId);
    }
}

void AgentIpcServer::closeClient(uint64_t connId) {
    auto it = clients_.find(connId);
    if (it == clients_.end()) return;
    if (it->second) {
        it->second->readNotifier.reset();
        it->second->writeNotifier.reset();
        if (it->second->fd >= 0) {
            ::close(it->second->fd);
            it->second->fd = -1;
        }
    }
    clients_.erase(it);
}

}  // namespace rawlab
