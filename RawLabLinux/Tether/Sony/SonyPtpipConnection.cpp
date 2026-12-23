#include "SonyPtpipConnection.h"

#include "sony2fuji_c.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimeZone>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>

namespace rawlab {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr milliseconds kCancelPoll{50};
constexpr std::chrono::seconds kKeepAliveInterval{10};
constexpr size_t kReceiveBlock = 64 * 1024;

struct Blob : sony2fuji_blob {
    Blob() : sony2fuji_blob{} {}
    ~Blob() { sony2fuji_release_blob(this); }
    Blob(const Blob&) = delete;
    Blob& operator=(const Blob&) = delete;
    const char* bytes() const { return static_cast<const char*>(data); }
    QByteArray copy() const { return QByteArray(bytes(), static_cast<qsizetype>(size_bytes)); }
};

bool set(const std::atomic<bool>* flag) { return flag != nullptr && flag->load(std::memory_order_acquire); }

QString systemError(const char* action) {
    return QStringLiteral("%1: %2").arg(QString::fromLatin1(action), QString::fromLocal8Bit(std::strerror(errno)));
}

uint64_t nowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<milliseconds>(Clock::now().time_since_epoch()).count());
}

// 新机型报告的是真正的时刻；老机型只给机身时钟的读数，按本地时区理解，与 USB 导入一致。
qint64 capturedAt(const QJsonObject& snapshot) {
    const uint16_t format = static_cast<uint16_t>(snapshot.value(QLatin1String("format")).toInteger());
    const uint32_t storage = static_cast<uint32_t>(snapshot.value(QLatin1String("storage")).toInteger());
    const QByteArray created = snapshot.value(QLatin1String("created")).toString().toUtf8();
    int64_t epochMs = 0;
    int32_t valid = 0;
    if (sony2fuji_sony_import_parse_capture_date_ms(format, storage, created.constData(), &epochMs, &valid) != SONY2FUJI_STATUS_OK || valid == 0) {
        return 0;
    }
    if (format == 0 && storage == 0) return epochMs / 1000;
    const QDateTime wallClock = QDateTime::fromMSecsSinceEpoch(epochMs, QTimeZone::UTC);
    return QDateTime(wallClock.date(), wallClock.time()).toSecsSinceEpoch();
}

}  // namespace

void SonyPtpipConnection::Socket::reset() {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

SonyPtpipConnection::SonyPtpipConnection(Endpoint endpoint, const ClientId& client, Timing timing,
                                         std::shared_ptr<const std::atomic<bool>> abort)
    : endpoint_(std::move(endpoint)), timing_(timing), abort_(std::move(abort)) {
    (void)sony2fuji_sony_session_create(SONY2FUJI_SONY_SESSION_IMPORTING, client.data(), "RawLab", &session_);
}

SonyPtpipConnection::~SonyPtpipConnection() { sony2fuji_sony_session_destroy(session_); }

CameraError SonyPtpipConnection::fail(CameraErrorCode code, const QString& detail) {
    alive_ = false;
    command_.reset();
    event_.reset();
    return {code, detail};
}

CameraError SonyPtpipConnection::waitFor(int fd, short events, Clock::time_point deadline, const std::atomic<bool>* cancel) {
    for (;;) {
        if (set(abort_.get()) || set(cancel)) return fail(CameraErrorCode::Cancelled, {});
        const auto left = std::chrono::duration_cast<milliseconds>(deadline - Clock::now());
        if (left.count() <= 0) return fail(CameraErrorCode::ConnectionLost, QStringLiteral("the camera stopped responding"));
        pollfd ready{fd, events, 0};
        const int count = ::poll(&ready, 1, static_cast<int>(std::min(left, kCancelPoll).count()));
        if (count < 0 && errno != EINTR) return fail(CameraErrorCode::ConnectionLost, systemError("poll"));
        if (count > 0) return {};
    }
}

CameraError SonyPtpipConnection::connect(Socket* target) {
    sockaddr_storage address{};
    socklen_t length = 0;
    if (!endpoint_.socketPath.isEmpty()) {
        auto& local = reinterpret_cast<sockaddr_un&>(address);
        const QByteArray path = endpoint_.socketPath.toLocal8Bit();
        if (path.size() >= static_cast<qsizetype>(sizeof(local.sun_path))) {
            return fail(CameraErrorCode::CameraFault, QStringLiteral("tunnel socket path is too long"));
        }
        local.sun_family = AF_UNIX;
        std::memcpy(local.sun_path, path.constData(), static_cast<size_t>(path.size()));
        length = sizeof(sockaddr_un);
    } else {
        auto& remote = reinterpret_cast<sockaddr_in&>(address);
        remote.sin_family = AF_INET;
        remote.sin_port = htons(endpoint_.port);
        if (::inet_pton(AF_INET, endpoint_.host.toLatin1().constData(), &remote.sin_addr) != 1) {
            return fail(CameraErrorCode::AddressNotAllowed, endpoint_.host);
        }
        length = sizeof(sockaddr_in);
    }
    target->reset();
    target->fd = ::socket(address.ss_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (target->fd < 0) return fail(CameraErrorCode::NoCamera, systemError("socket"));
    if (address.ss_family == AF_INET) {
        const int on = 1;
        (void)::setsockopt(target->fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    }
    if (::connect(target->fd, reinterpret_cast<const sockaddr*>(&address), length) == 0) return {};
    if (errno != EINPROGRESS) return fail(CameraErrorCode::NoCamera, systemError("connect"));
    if (CameraError error = waitFor(target->fd, POLLOUT, Clock::now() + timing_.connect, nullptr)) {
        if (error.code == CameraErrorCode::ConnectionLost) error.code = CameraErrorCode::NoCamera;
        return error;
    }
    int result = 0;
    socklen_t size = sizeof(result);
    if (::getsockopt(target->fd, SOL_SOCKET, SO_ERROR, &result, &size) != 0 || result != 0) {
        errno = result;
        return fail(CameraErrorCode::NoCamera, systemError("connect"));
    }
    return {};
}

CameraError SonyPtpipConnection::send(Socket& socket, const char* data, size_t size, const std::atomic<bool>* cancel) {
    const auto deadline = Clock::now() + timing_.stall;
    while (size > 0) {
        if (CameraError error = waitFor(socket.fd, POLLOUT, deadline, cancel)) return error;
        const ssize_t sent = ::send(socket.fd, data, size, MSG_NOSIGNAL);
        if (sent < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            return fail(CameraErrorCode::ConnectionLost, systemError("send"));
        }
        data += sent;
        size -= static_cast<size_t>(sent);
    }
    return {};
}

// size 是会话机说还缺的字节数，由对方的数据包声明，不能照单全收地分配内存：按块收，收到多少占多少。
CameraError SonyPtpipConnection::receive(Socket& socket, size_t size, std::vector<uint8_t>* bytes, const std::atomic<bool>* cancel) {
    bytes->resize(std::clamp<size_t>(size, 1, kReceiveBlock));
    const auto deadline = Clock::now() + timing_.stall;
    for (size_t received = 0; received < bytes->size();) {
        if (CameraError error = waitFor(socket.fd, POLLIN, deadline, cancel)) return error;
        const ssize_t count = ::recv(socket.fd, bytes->data() + received, bytes->size() - received, 0);
        if (count == 0) return fail(CameraErrorCode::ConnectionLost, QStringLiteral("the camera closed the connection"));
        if (count < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            return fail(CameraErrorCode::ConnectionLost, systemError("receive"));
        }
        received += static_cast<size_t>(count);
    }
    return {};
}

// 会话机只用文字说明原因。能对应到用户可以处理的情况时换成专门的错误码，其余原样留作诊断。
CameraError SonyPtpipConnection::sessionError() {
    const QString reason = QString::fromUtf8(sony2fuji_sony_session_last_error(session_));
    CameraErrorCode code = CameraErrorCode::CameraFault;
    if (reason == QLatin1String("Photo limit exceeded")) code = CameraErrorCode::TooManyPhotos;
    else if (reason.contains(QLatin1String("unavailable"))) code = CameraErrorCode::NotSupported;
    return fail(code, reason);
}

CameraError SonyPtpipConnection::drive(const std::atomic<bool>* cancel, const Progress* progress) {
    std::vector<uint8_t> bytes;
    quint64 received = 0;
    for (;;) {
        sony2fuji_sony_session_action action = SONY2FUJI_SONY_SESSION_ACTION_ERROR;
        size_t needed = 0;
        uint32_t sleepMs = 0;
        if (sony2fuji_sony_session_step(session_, nowMs(), &action, &needed, &sleepMs) != SONY2FUJI_STATUS_OK) return sessionError();
        lastCommandAt_ = Clock::now();
        CameraError error;
        sony2fuji_status status = SONY2FUJI_STATUS_OK;
        switch (action) {
            case SONY2FUJI_SONY_SESSION_ACTION_DONE: return {};
            case SONY2FUJI_SONY_SESSION_ACTION_SEND_CMD:
            case SONY2FUJI_SONY_SESSION_ACTION_SEND_EVT: {
                const bool command = action == SONY2FUJI_SONY_SESSION_ACTION_SEND_CMD;
                Blob outgoing;
                status = command ? sony2fuji_sony_session_take_cmd_outgoing(session_, &outgoing)
                                 : sony2fuji_sony_session_take_evt_outgoing(session_, &outgoing);
                if (status == SONY2FUJI_STATUS_OK) error = send(command ? command_ : event_, outgoing.bytes(), outgoing.size_bytes, cancel);
                break;
            }
            case SONY2FUJI_SONY_SESSION_ACTION_RECV_CMD:
                error = receive(command_, needed, &bytes, cancel);
                if (error) break;
                status = sony2fuji_sony_session_feed_cmd(session_, bytes.data(), bytes.size());
                received += bytes.size();
                if (progress != nullptr) (*progress)(received);
                break;
            case SONY2FUJI_SONY_SESSION_ACTION_OPEN_EVT:
                error = connect(&event_);
                if (!error) status = sony2fuji_sony_session_notify_evt_opened(session_);
                break;
            case SONY2FUJI_SONY_SESSION_ACTION_RECV_EVT: {
                error = receive(event_, needed, &bytes, cancel);
                uint16_t code = 0;
                int32_t hasEvent = 0;
                if (!error) status = sony2fuji_sony_session_feed_evt(session_, bytes.data(), bytes.size(), &code, &hasEvent);
                break;
            }
            case SONY2FUJI_SONY_SESSION_ACTION_SLEEP_MS: {
                const auto until = Clock::now() + milliseconds(sleepMs);
                while (Clock::now() < until && !error) {
                    if (set(abort_.get()) || set(cancel)) error = fail(CameraErrorCode::Cancelled, {});
                    else (void)::poll(nullptr, 0, static_cast<int>(std::min<int64_t>(sleepMs, kCancelPoll.count())));
                }
                break;
            }
            default: return sessionError();
        }
        if (error) return error;
        if (status != SONY2FUJI_STATUS_OK) return sessionError();
    }
}

CameraError SonyPtpipConnection::begin(int status, const std::atomic<bool>* cancel, const Progress* progress) {
    if (status != SONY2FUJI_STATUS_OK) return sessionError();
    return drive(cancel, progress);
}

CameraError SonyPtpipConnection::open(CameraInfo* info) {
    if (session_ == nullptr) return fail(CameraErrorCode::CameraFault, QStringLiteral("no camera session"));
    if (CameraError error = connect(&command_)) return error;
    alive_ = true;
    if (CameraError error = begin(sony2fuji_sony_session_begin_handshake(session_, nowMs()), nullptr)) return error;
    // 握手已经读过机型信息，但 ABI 不给出；保活请求返回同一份内容。
    if (CameraError error = begin(sony2fuji_sony_session_begin_keep_alive(session_), nullptr)) return error;
    Blob device, manufacturer, model, serial;
    sony2fuji_sony_device_info* parsed = nullptr;
    const bool known = sony2fuji_sony_session_get_result_blob(session_, &device) == SONY2FUJI_STATUS_OK &&
        sony2fuji_sony_parse_device_info(static_cast<const uint8_t*>(device.data), device.size_bytes, &parsed) == SONY2FUJI_STATUS_OK;
    if (known) {
        *info = {QString::fromUtf8(sony2fuji_sony_device_info_manufacturer(parsed)),
                 QString::fromUtf8(sony2fuji_sony_device_info_model(parsed)),
                 QString::fromUtf8(sony2fuji_sony_device_info_serial(parsed)).trimmed()};
        sony2fuji_sony_device_info_free(parsed);
        return {};
    }
    return fail(CameraErrorCode::CameraFault, QStringLiteral("invalid device info"));
}

void SonyPtpipConnection::finish(milliseconds timeout) {
    if (!alive_) return;
    abort_.reset();  // 断开时取消标志已经置位，不能让它拦下这次告别
    timing_.stall = timeout;
    (void)begin(sony2fuji_sony_session_begin_finish(session_), nullptr);
    alive_ = false;
}

CameraError SonyPtpipConnection::list(std::vector<SonyAsset>* assets, const std::atomic<bool>& cancel) {
    assets->clear();
    if (CameraError error = begin(sony2fuji_sony_session_begin_list_assets(session_), &cancel)) return error;
    Blob json;
    if (sony2fuji_sony_session_get_assets_json(session_, &json) != SONY2FUJI_STATUS_OK) return sessionError();
    for (const QJsonValue& entry : QJsonDocument::fromJson(json.copy()).array()) {
        const QJsonObject snapshot = entry[QLatin1String("snapshot")].toObject();
        assets->push_back({static_cast<quint32>(snapshot.value(QLatin1String("content")).toInteger()),
                           static_cast<quint32>(snapshot.value(QLatin1String("file")).toInteger()),
                           static_cast<quint32>(snapshot.value(QLatin1String("slot")).toInteger(1)),
                           snapshot.value(QLatin1String("name")).toString(),
                           static_cast<quint64>(snapshot.value(QLatin1String("size")).toInteger()), capturedAt(snapshot)});
    }
    return {};
}

CameraError SonyPtpipConnection::preview(const SonyAsset& asset, bool large, QByteArray* jpeg, const std::atomic<bool>& cancel) {
    if (CameraError error = begin(sony2fuji_sony_session_begin_preview(session_, asset.content, asset.file, asset.slot, large ? 1 : 0), &cancel)) {
        return error;
    }
    Blob blob;
    if (sony2fuji_sony_session_get_result_blob(session_, &blob) != SONY2FUJI_STATUS_OK) return sessionError();
    *jpeg = blob.copy();
    return {};
}

CameraError SonyPtpipConnection::download(const SonyAsset& asset, const BytesHandler& handler, const Progress& progress,
                                          const std::atomic<bool>& cancel) {
    const Progress bounded = [&](quint64 received) { progress(std::min(received, asset.size)); };
    if (CameraError error = begin(sony2fuji_sony_session_begin_download(session_, asset.content, asset.file, asset.slot, asset.size),
                                  &cancel, &bounded)) {
        return error;
    }
    Blob original;
    if (sony2fuji_sony_session_get_result_blob(session_, &original) != SONY2FUJI_STATUS_OK) return sessionError();
    // 大小不符或文件头不是它声称的格式，说明拿到的不是原件（例如相机给了预览图），不能存。
    if (original.size_bytes != asset.size) {
        return {CameraErrorCode::TransferIncomplete, QStringLiteral("received %1 of %2 bytes").arg(original.size_bytes).arg(asset.size)};
    }
    if (sony2fuji_sony_validate_photo_header(asset.name.toUtf8().constData(), static_cast<const uint8_t*>(original.data),
                                             std::min<size_t>(original.size_bytes, 16)) == 0) {
        return {CameraErrorCode::TransferIncomplete, QStringLiteral("content does not match the file type")};
    }
    handler(original.bytes(), original.size_bytes);
    return {};
}

CameraError SonyPtpipConnection::idle(int timeoutMs) {
    pollfd ready[] = {{command_.fd, POLLIN, 0}, {event_.fd, POLLIN, 0}};
    const bool due = Clock::now() - lastCommandAt_ >= kKeepAliveInterval;
    if (!due && ::poll(ready, 2, timeoutMs) <= 0) return {};
    // 没有请求在途时命令通道不该有数据，多半是断线，发一次保活就能分辨。
    if (due || ready[0].revents != 0) return begin(sony2fuji_sony_session_begin_keep_alive(session_), nullptr);
    uint8_t bytes[4096];
    const ssize_t count = ::recv(event_.fd, bytes, sizeof(bytes), 0);
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) return {};
    if (count <= 0) return fail(CameraErrorCode::ConnectionLost, QStringLiteral("the camera closed the event channel"));
    uint16_t code = 0;
    int32_t hasEvent = 0;
    if (sony2fuji_sony_session_feed_evt(session_, bytes, static_cast<size_t>(count), &code, &hasEvent) != SONY2FUJI_STATUS_OK) {
        return fail(CameraErrorCode::ConnectionLost, QStringLiteral("invalid camera event"));
    }
    // 相机的探测请求要在事件通道上回答。
    Blob reply;
    if (sony2fuji_sony_session_take_evt_outgoing(session_, &reply) != SONY2FUJI_STATUS_OK || reply.size_bytes == 0) return {};
    return send(event_, reply.bytes(), reply.size_bytes, nullptr);
}

}  // namespace rawlab
