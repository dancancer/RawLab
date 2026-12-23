#include "AgentIpcServer.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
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
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace rawlab {

namespace {

QString expandUserTilde(const QString& raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed == QStringLiteral("~")) {
        return QDir::homePath();
    }
    if (trimmed.startsWith(QStringLiteral("~/"))) {
        return QDir(QDir::homePath()).filePath(trimmed.mid(2));
    }
    return trimmed;
}

bool setFdNonBlockingAndCloExec(int fd) noexcept {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return false;
    }
    const int fdFlags = ::fcntl(fd, F_GETFD, 0);
    if (fdFlags >= 0) {
        (void)::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);
    }
    return true;
}

}  // namespace

AgentIpcServer::AgentIpcServer(QObject* parent) : QObject(parent) {}

AgentIpcServer::~AgentIpcServer() {
    stop();
}

QString AgentIpcServer::defaultIpcDir(const QString& overrideDir) {
    if (!overrideDir.trimmed().isEmpty()) {
        return QDir::cleanPath(expandUserTilde(overrideDir));
    }
    if (const char* envDir = std::getenv("RAWLAB_AGENT_IPC_DIR"); envDir != nullptr && *envDir != '\0') {
        return QDir::cleanPath(expandUserTilde(QString::fromUtf8(envDir)));
    }
    if (const char* xdgData = std::getenv("XDG_DATA_HOME"); xdgData != nullptr && *xdgData != '\0') {
        return QDir::cleanPath(QDir(expandUserTilde(QString::fromUtf8(xdgData))).filePath(QStringLiteral("RawLab/Agent")));
    }
    return QDir::cleanPath(QDir::home().filePath(QStringLiteral(".local/share/RawLab/Agent")));
}

QString AgentIpcServer::generateWindowId() {
    if (const char* envWin = std::getenv("RAWLAB_AGENT_WINDOW_ID"); envWin != nullptr && *envWin != '\0') {
        const QString cand = QString::fromUtf8(envWin).trimmed();
        if (isValidWindowId(cand)) {
            return cand;
        }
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
    if (a.isEmpty() || a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0u;
    for (qsizetype i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a.at(i)) ^ static_cast<unsigned char>(b.at(i));
    }
    return diff == 0u;
}

bool AgentIpcServer::isValidWindowId(const QString& windowId) {
    if (windowId.isEmpty() || windowId.size() > 64) {
        return false;
    }
    if (windowId == QStringLiteral(".") || windowId == QStringLiteral("..") || windowId.contains(QStringLiteral(".."))) {
        return false;
    }
    for (const QChar ch : windowId) {
        if (ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QChar('\0') || ch.unicode() < 32) {
            return false;
        }
    }
    return true;
}

void AgentIpcServer::setRpcDispatcher(RpcDispatchFn dispatcher) {
    dispatcher_ = std::move(dispatcher);
}

bool AgentIpcServer::ensureSecureDirectory(const QString& dirPath, QString* errorOut) {
    const QByteArray utf8 = dirPath.toUtf8();
    struct stat st {};
    if (::lstat(utf8.constData(), &st) == 0) {
        if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
            if (errorOut) *errorOut = QStringLiteral("IPC directory path is a symlink or non-directory");
            return false;
        }
        if (st.st_uid != ::getuid()) {
            if (errorOut) *errorOut = QStringLiteral("IPC directory is not owned by current user");
            return false;
        }
        if (::chmod(utf8.constData(), 0700) != 0) {
            if (errorOut) *errorOut = QStringLiteral("Failed to enforce 0700 on IPC directory");
            return false;
        }
        return true;
    }

    QDir dir;
    if (!dir.mkpath(dirPath)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create IPC directory: %1").arg(dirPath);
        return false;
    }
    if (::lstat(utf8.constData(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) {
        if (errorOut) *errorOut = QStringLiteral("IPC directory failed post-creation ownership/symlink verification");
        return false;
    }
    if (::chmod(utf8.constData(), 0700) != 0) {
        if (errorOut) *errorOut = QStringLiteral("Failed to chmod 0700 on created IPC directory");
        return false;
    }
    return true;
}

bool AgentIpcServer::isProcessAlive(qint64 pid) noexcept {
    if (pid <= 0) return false;
    if (::kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno == EPERM;
}

void AgentIpcServer::sweepStaleFiles() {
    QDir dir(directoryPath_);
    const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    const QString canonicalDir = QDir(directoryPath_).canonicalPath();
    for (const QFileInfo& fi : entries) {
        if (fi.isSymLink()) continue;
        const QString name = fi.fileName();
        const bool isDisc = (name.startsWith(QStringLiteral("window-")) && name.endsWith(QStringLiteral(".json"))) ||
                            name == QStringLiteral("active.json") ||
                            name == QStringLiteral("ipc-active.json");
        if (!isDisc) continue;
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        f.close();
        if (!doc.isObject()) continue;
        const qint64 pid = doc.object().value(QStringLiteral("pid")).toVariant().toLongLong();
        if (pid <= 0 || isProcessAlive(pid)) continue;
        ::unlink(fi.absoluteFilePath().toUtf8().constData());
        const QString ep = doc.object().value(QStringLiteral("endpoint")).toString();
        if (!ep.isEmpty()) {
            const QFileInfo epInfo(ep);
            if (!epInfo.isSymLink() && epInfo.dir().canonicalPath() == canonicalDir) {
                ::unlink(ep.toUtf8().constData());
            }
        }
    }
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
    (void)::chmod(destUtf8.constData(), 0600);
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
    if (!writeAtomicSecureFile(bytes, discoveryFilePath_, errorOut)) {
        return false;
    }
    if (markActive) {
        if (!writeAtomicSecureFile(bytes, activeFilePath_, errorOut)) {
            return false;
        }
    }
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
    if (!ensureSecureDirectory(dirPath, errorOut)) {
        return false;
    }

    windowId_ = resolvedWinId;
    directoryPath_ = dirPath;
    activePhotoPath_ = activePhotoPath;
    startedAtMs_ = QDateTime::currentMSecsSinceEpoch();
    bearerToken_ = generateBearerToken();

    sweepStaleFiles();

    const qint64 pid = static_cast<qint64>(::getpid());
    const QString preferredSock = QDir(directoryPath_).filePath(
        QStringLiteral("rawlab-agent-v1-%1-%2.sock").arg(pid).arg(windowId_)
    );
    struct sockaddr_un addr {};
    const size_t maxSunLen = sizeof(addr.sun_path) - 1u;
    if (static_cast<size_t>(preferredSock.toUtf8().size()) <= maxSunLen) {
        socketPath_ = preferredSock;
    } else {
        socketPath_ = QDir(directoryPath_).filePath(QStringLiteral("rl-%1-%2.sock").arg(pid).arg(windowId_));
    }
    const QByteArray sockUtf8 = socketPath_.toUtf8();
    if (static_cast<size_t>(sockUtf8.size()) > maxSunLen) {
        if (errorOut) *errorOut = QStringLiteral("Unix domain socket path exceeds sun_path limit");
        return false;
    }

    discoveryFilePath_ = QDir(directoryPath_).filePath(QStringLiteral("window-%1.json").arg(windowId_));
    activeFilePath_ = QDir(directoryPath_).filePath(QStringLiteral("active.json"));

    ::unlink(sockUtf8.constData());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create AF_UNIX socket");
        return false;
    }
    (void)setFdNonBlockingAndCloExec(fd);
    (void)::fchmod(fd, 0600);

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
    if (!socketPath_.isEmpty()) {
        ::unlink(socketPath_.toUtf8().constData());
    }
    if (!discoveryFilePath_.isEmpty()) {
        ::unlink(discoveryFilePath_.toUtf8().constData());
    }
    if (!activeFilePath_.isEmpty()) {
        QFile f(activeFilePath_);
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
            f.close();
            if (doc.isObject() &&
                doc.object().value(QStringLiteral("window_id")).toString() == windowId_ &&
                doc.object().value(QStringLiteral("pid")).toVariant().toLongLong() == static_cast<qint64>(::getpid())) {
                ::unlink(activeFilePath_.toUtf8().constData());
            }
        }
    }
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
        const int clientFd = ::accept(listenFd_, nullptr, nullptr);
        if (clientFd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        (void)setFdNonBlockingAndCloExec(clientFd);
        const uint64_t connId = nextConnId_++;
        auto conn = std::make_unique<ClientConnection>();
        conn->fd = clientFd;
        conn->connId = connId;
        conn->readNotifier = std::make_unique<QSocketNotifier>(clientFd, QSocketNotifier::Read, this);
        connect(conn->readNotifier.get(), &QSocketNotifier::activated, this, [this, connId] {
            onClientReadable(connId);
        });
        clients_.emplace(connId, std::move(conn));
    }
}

void AgentIpcServer::onClientReadable(uint64_t connId) {
    auto it = clients_.find(connId);
    if (it == clients_.end() || !it->second) return;
    ClientConnection& conn = *it->second;

    char buf[16384];
    bool peerClosed = false;
    while (true) {
        const ssize_t n = ::read(conn.fd, buf, sizeof(buf));
        if (n > 0) {
            conn.readBuffer.append(buf, static_cast<qsizetype>(n));
            if (static_cast<size_t>(conn.readBuffer.size()) > kMaxFrameBytes) {
                const AgentRpcException ex(AgentRpcErrorCode::InvalidRequest, QStringLiteral("Request frame exceeds max_frame_bytes"));
                const QJsonObject errObj = ex.toErrorObject(windowId_);
                sendJsonResponse(connId, QJsonValue(QJsonValue::Null), nullptr, &errObj);
                closeClient(connId);
                return;
            }
            continue;
        }
        if (n == 0) {
            peerClosed = true;
            break;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        closeClient(connId);
        return;
    }

    processNextLine(connId);
    if (peerClosed) {
        auto afterIt = clients_.find(connId);
        if (afterIt != clients_.end() && afterIt->second && !afterIt->second->inFlight) {
            closeClient(connId);
        }
    }
}

void AgentIpcServer::processNextLine(uint64_t connId) {
    auto it = clients_.find(connId);
    if (it == clients_.end() || !it->second) return;
    ClientConnection& conn = *it->second;
    if (conn.inFlight) return;

    while (true) {
        const qsizetype nlIdx = conn.readBuffer.indexOf('\n');
        if (nlIdx < 0) return;
        const QByteArray line = conn.readBuffer.left(nlIdx).trimmed();
        conn.readBuffer.remove(0, nlIdx + 1);
        if (line.isEmpty()) continue;
        dispatchFrameLine(connId, line);
        return;
    }
}

void AgentIpcServer::dispatchFrameLine(uint64_t connId, const QByteArray& line) {
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        const AgentRpcException ex(AgentRpcErrorCode::InvalidRequest, QStringLiteral("Invalid JSON-RPC request"));
        const QJsonObject errObj = ex.toErrorObject(windowId_);
        sendJsonResponse(connId, QJsonValue(QJsonValue::Null), nullptr, &errObj);
        processNextLine(connId);
        return;
    }

    const QJsonObject root = doc.object();
    const QJsonValue reqId = root.contains(QStringLiteral("id")) ? root.value(QStringLiteral("id")) : QJsonValue(QJsonValue::Null);
    const QString method = root.value(QStringLiteral("method")).toString();
    if (root.value(QStringLiteral("jsonrpc")).toString() != QStringLiteral("2.0") || method.isEmpty()) {
        const AgentRpcException ex(AgentRpcErrorCode::InvalidRequest, QStringLiteral("Malformed JSON-RPC 2.0 envelope"));
        const QJsonObject errObj = ex.toErrorObject(windowId_);
        sendJsonResponse(connId, reqId, nullptr, &errObj);
        processNextLine(connId);
        return;
    }

    QJsonObject params = root.value(QStringLiteral("params")).isObject()
        ? root.value(QStringLiteral("params")).toObject()
        : QJsonObject{};

    const QString providedToken = params.value(QStringLiteral("_auth")).toObject().value(QStringLiteral("token")).toString();
    if (!timingSafeEqual(providedToken.toUtf8(), bearerToken_.toUtf8())) {
        const AgentRpcException ex(AgentRpcErrorCode::PermissionDenied, QStringLiteral("Invalid or missing IPC bearer token"));
        const QJsonObject errObj = ex.toErrorObject(windowId_);
        sendJsonResponse(connId, reqId, nullptr, &errObj);
        processNextLine(connId);
        return;
    }
    params.remove(QStringLiteral("_auth"));

    const QString requestedWin = params.value(QStringLiteral("window_id")).toString();
    if (!requestedWin.isEmpty() && requestedWin != windowId_) {
        QJsonObject data;
        data.insert(QStringLiteral("reason"), QStringLiteral("window_not_found"));
        data.insert(QStringLiteral("window_id"), requestedWin);
        const AgentRpcException ex(
            AgentRpcErrorCode::WindowNotFound,
            QStringLiteral("Window '%1' not found").arg(requestedWin),
            data
        );
        const QJsonObject errObj = ex.toErrorObject(requestedWin);
        sendJsonResponse(connId, reqId, nullptr, &errObj);
        processNextLine(connId);
        return;
    }

    if (!dispatcher_) {
        const AgentRpcException ex(AgentRpcErrorCode::InternalError, QStringLiteral("Window RPC dispatcher unavailable"));
        const QJsonObject errObj = ex.toErrorObject(windowId_);
        sendJsonResponse(connId, reqId, nullptr, &errObj);
        processNextLine(connId);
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
        self->sendJsonResponse(connId, reqId, errorObj ? nullptr : &resultObj, errorObj);
        self->processNextLine(connId);
    });
}

void AgentIpcServer::sendJsonResponse(
    uint64_t connId,
    const QJsonValue& reqId,
    const QJsonObject* resultObj,
    const QJsonObject* errorObj
) {
    auto it = clients_.find(connId);
    if (it == clients_.end() || !it->second || it->second->fd < 0) return;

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
    if (!writeAllToFd(it->second->fd, line)) {
        closeClient(connId);
    }
}

bool AgentIpcServer::writeAllToFd(int fd, const QByteArray& framedLine) {
    qsizetype sent = 0;
    while (sent < framedLine.size()) {
        const ssize_t n = ::send(
            fd,
            framedLine.constData() + sent,
            static_cast<size_t>(framedLine.size() - sent),
            MSG_NOSIGNAL
        );
        if (n > 0) {
            sent += static_cast<qsizetype>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        }
        return false;
    }
    return true;
}

void AgentIpcServer::closeClient(uint64_t connId) {
    auto it = clients_.find(connId);
    if (it == clients_.end()) return;
    if (it->second) {
        it->second->readNotifier.reset();
        if (it->second->fd >= 0) {
            ::close(it->second->fd);
            it->second->fd = -1;
        }
    }
    clients_.erase(it);
}

}  // namespace rawlab
