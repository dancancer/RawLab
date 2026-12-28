#pragma once

#include <QByteArray>
#include <QString>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <list>
#include <mutex>
#include <thread>
#include <vector>

// 在 127.0.0.1 上说真实 PTP/IP 帧的假 Sony 相机。帧格式取自 lutools/tests/sony_ptpip_session_tests.cpp，
// 每个连接一个线程，测试线程随时可以改变它的行为。
class LoopbackSonyCamera {
public:
    struct Photo {
        quint32 content = 0;
        quint32 slot = 1;
        QByteArray name;
        QByteArray bytes;
        quint64 createdMs = 0;
        QByteArray preview;
        quint64 listedSize = 0;  // 0 表示如实报告
    };
    enum class Fault {
        None,
        RejectClient,      // 命令通道初始化被拒
        GarbageHeader,     // 数据包声明的长度小于包头
        HugeHeader,        // 声明将近 4 GiB 的数据包
        WrongTransaction,  // 数据属于别的请求
        TruncatedData,     // 声明的总长没有发完就结束
        ShortChunk,        // 数据块比请求的小
        Refuse,            // 用 PTP 错误码回答
        Stall,             // 不再回答
        HangUp,            // 发到一半断开
    };

    LoopbackSonyCamera() {
        listener_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof(address);
        (void)::bind(listener_, reinterpret_cast<sockaddr*>(&address), length);
        (void)::listen(listener_, 8);
        (void)::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
        port_ = ntohs(address.sin_port);
        acceptor_ = std::thread([this] { accept(); });
    }
    ~LoopbackSonyCamera() {
        stopping_ = true;
        ::shutdown(listener_, SHUT_RDWR);
        acceptor_.join();
        hangUp();
        for (std::thread& worker : workers_) worker.join();
        ::close(listener_);
    }

    quint16 port() const { return port_; }
    void set(const std::function<void(LoopbackSonyCamera&)>& change) {
        std::lock_guard<std::mutex> lock(mutex);
        change(*this);
    }
    int count(quint16 operation) {
        std::lock_guard<std::mutex> lock(mutex);
        return static_cast<int>(std::count(operations.begin(), operations.end(), operation));
    }
    // 像走出 Wi-Fi 范围那样断开所有连接。
    void hangUp() {
        std::lock_guard<std::mutex> lock(mutex);
        for (const int fd : open_) ::shutdown(fd, SHUT_RDWR);
    }
    void sendEvent(quint16 code) {
        std::lock_guard<std::mutex> lock(mutex);
        QByteArray payload;
        u16(payload, code);
        u32(payload, 0);
        for (int i = 0; i < 3; ++i) u32(payload, 0);
        for (const int fd : events_) write(fd, packet(8, payload));
    }

    static constexpr quint16 kDeviceInfo = 0x1001, kPage = 0x923c, kChunk = 0x923d, kPreview = 0x923e, kLegacyObject = 0x1009,
                             kLeaveContents = 0x9212;

    // 以下用 set() 修改。
    std::mutex mutex;
    std::vector<Photo> photos;
    Fault fault = Fault::None;
    quint16 faultyOperation = 0;  // 哪个操作出错，0 表示没有
    int faultsLeft = -1;          // 出错几次后恢复正常，-1 表示一直出错
    int chunkDelayMs = 0;
    bool legacy = false;
    bool photoOperations = true;
    bool accepting = true;
    QByteArray serial = "3282933";
    std::vector<quint16> operations;
    int connections = 0;

private:
    static void u16(QByteArray& out, quint16 v) { for (int i = 0; i < 2; ++i) out.append(static_cast<char>(v >> (8 * i))); }
    static void u32(QByteArray& out, quint32 v) { for (int i = 0; i < 4; ++i) out.append(static_cast<char>(v >> (8 * i))); }
    static void u64(QByteArray& out, quint64 v) { for (int i = 0; i < 8; ++i) out.append(static_cast<char>(v >> (8 * i))); }
    static quint32 readU32(const QByteArray& in, qsizetype at) {
        quint32 v = 0;
        for (int i = 0; i < 4 && at + i < in.size(); ++i) v |= quint32(quint8(in[at + i])) << (8 * i);
        return v;
    }
    static void text(QByteArray& out, const QByteArray& s) {
        if (s.isEmpty()) return void(out.append('\0'));
        out.append(static_cast<char>(s.size() + 1));
        for (const char c : s) out.append(c).append('\0');
        out.append(2, '\0');
    }
    static QByteArray packet(quint32 type, const QByteArray& payload) {
        QByteArray out;
        u32(out, static_cast<quint32>(8 + payload.size()));
        u32(out, type);
        return out + payload;
    }
    static QByteArray response(quint32 transaction, quint16 code = 0x2001) {
        QByteArray payload;
        u16(payload, code);
        u32(payload, transaction);
        return packet(7, payload);
    }

    static bool write(int fd, const QByteArray& bytes) {
        for (qsizetype sent = 0; sent < bytes.size();) {
            const ssize_t n = ::send(fd, bytes.constData() + sent, static_cast<size_t>(bytes.size() - sent), MSG_NOSIGNAL);
            if (n <= 0) return false;
            sent += n;
        }
        return true;
    }
    static bool read(int fd, QByteArray* bytes, qsizetype size) {
        bytes->resize(size);
        for (qsizetype got = 0; got < size;) {
            const ssize_t n = ::recv(fd, bytes->data() + got, static_cast<size_t>(size - got), 0);
            if (n <= 0) return false;
            got += n;
        }
        return true;
    }

    void accept() {
        while (!stopping_) {
            const int fd = ::accept4(listener_, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0) return;
            std::lock_guard<std::mutex> lock(mutex);
            if (!accepting || stopping_) {
                ::close(fd);
                continue;
            }
            ++connections;
            open_.push_back(fd);
            workers_.emplace_back([this, fd] { serve(fd); });
        }
    }

    void serve(int fd) {
        QByteArray header, payload;
        while (read(fd, &header, 8) && read(fd, &payload, static_cast<qsizetype>(readU32(header, 0)) - 8)) {
            const quint32 type = readU32(header, 4);
            if (type == 1) {
                const std::lock_guard<std::mutex> lock(mutex);
                if (fault == Fault::RejectClient) {
                    QByteArray reason;
                    u32(reason, 1);
                    write(fd, packet(5, reason));
                    continue;
                }
                QByteArray ack;
                u32(ack, 77);
                ack.append(16, 'g');
                u16(ack, 0);
                u32(ack, 0x10000);
                write(fd, packet(2, ack));
            } else if (type == 3) {
                const std::lock_guard<std::mutex> lock(mutex);
                events_.push_back(fd);
                write(fd, packet(4, {}));
            } else if (type == 6 && !answer(fd, payload)) {
                break;
            }
        }
        const std::lock_guard<std::mutex> lock(mutex);
        open_.remove(fd);
        events_.remove(fd);
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }

    // 返回 false 表示断开这个连接。
    bool answer(int fd, const QByteArray& request) {
        const quint16 operation = static_cast<quint16>(readU32(request, 4) & 0xffff);
        const quint32 transaction = readU32(request, 6);
        const auto parameter = [&request](int index) { return readU32(request, 10 + 4 * index); };
        QByteArray data;
        quint16 code = 0x2001;
        Fault active = Fault::None;
        int delay = 0;
        {
            const std::lock_guard<std::mutex> lock(mutex);
            operations.push_back(operation);
            code = respond(operation, parameter, &data);
            if (operation == faultyOperation && faultsLeft != 0) {
                active = fault;
                if (faultsLeft > 0) --faultsLeft;
            }
            if (operation == kChunk) delay = chunkDelayMs;
        }
        if (code != 0x2001 || data.isNull()) return write(fd, response(transaction, code));

        QByteArray start;
        u32(start, transaction);
        const quint64 declared = static_cast<quint64>(data.size());
        switch (active) {
            case Fault::Refuse: return write(fd, response(transaction, 0x2002));
            case Fault::Stall: {
                pollfd closed{fd, POLLIN, 0};
                while (!stopping_ && ::poll(&closed, 1, 20) == 0) {}
                return false;
            }
            case Fault::GarbageHeader: {
                QByteArray bad;
                u32(bad, 3);
                u32(bad, 9);
                return write(fd, bad);
            }
            case Fault::HugeHeader: {
                QByteArray bad;
                u32(bad, 0xfffffff0u);
                u32(bad, 10);
                return write(fd, bad);
            }
            case Fault::ShortChunk: data.chop(1); break;
            default: break;
        }
        u64(start, active == Fault::ShortChunk ? declared - 1 : declared);
        if (!write(fd, packet(9, start))) return false;
        if (active == Fault::HangUp) {
            QByteArray half;
            u32(half, transaction);
            write(fd, packet(10, half + data.first(data.size() / 2)));
            return false;
        }
        if (active == Fault::TruncatedData) data.truncate(data.size() / 2);
        const quint32 owner = active == Fault::WrongTransaction ? transaction + 9 : transaction;
        constexpr qsizetype kPiece = 200000;
        for (qsizetype at = 0;;) {
            const QByteArray piece = data.mid(at, kPiece);
            at += piece.size();
            QByteArray body;
            u32(body, owner);
            const bool last = at >= data.size();
            if (delay > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
            if (!write(fd, packet(last ? 12 : 10, body + piece))) return false;
            if (last) break;
        }
        return write(fd, response(transaction));
    }

    const Photo* find(quint32 content) const {
        const auto it = std::find_if(photos.begin(), photos.end(), [content](const Photo& photo) { return photo.content == content; });
        return it == photos.end() ? nullptr : &*it;
    }

    quint16 respond(quint16 operation, const std::function<quint32(int)>& parameter, QByteArray* data) const {
        switch (operation) {
            case kDeviceInfo: *data = deviceInfo(); return 0x2001;
            case 0x9202:
                u16(*data, 0x012c);
                u32(*data, 1);
                u16(*data, 0x500a);
                u32(*data, 1);
                u16(*data, 0xd2e4);
                return 0x2001;
            case 0x923b: {
                const auto total = std::count_if(photos.begin(), photos.end(), [&](const Photo& p) { return p.slot == parameter(0); });
                if (total == 0) return 0x201d;
                u32(*data, static_cast<quint32>(total));
                return 0x2001;
            }
            case kPage: {
                const quint64 cursor = parameter(0) | quint64(parameter(1)) << 32;
                std::vector<const Photo*> page;
                for (const Photo& photo : photos) {
                    if (photo.slot == parameter(3) && photo.createdMs >= cursor && page.size() < 100) page.push_back(&photo);
                }
                *data = QByteArray(144, '\0');
                u32(*data, static_cast<quint32>(page.size()));
                for (const Photo* photo : page) *data += entry(*photo);
                return 0x2001;
            }
            case kPreview: {
                const Photo* photo = find(parameter(0));
                if (photo == nullptr || photo->preview.isEmpty()) return 0x2010;
                *data = photo->preview;
                return 0x2001;
            }
            case kChunk: {
                const Photo* photo = find(parameter(0));
                if (photo == nullptr) return 0x2009;
                *data = photo->bytes.mid(static_cast<qsizetype>(parameter(2) | quint64(parameter(3)) << 32), parameter(4));
                if (data->isEmpty()) *data = QByteArray("");
                return 0x2001;
            }
            case 0x1004:
                u32(*data, 1);
                u32(*data, 0x00010001);
                return 0x2001;
            case 0x1007:
                u32(*data, static_cast<quint32>(photos.size()));
                for (const Photo& photo : photos) u32(*data, photo.content);
                return 0x2001;
            case 0x1008: {
                const Photo* photo = find(parameter(0));
                if (photo == nullptr) return 0x2009;
                u32(*data, 0x00010001);
                u16(*data, 0xb101);
                u16(*data, 0);
                u32(*data, static_cast<quint32>(photo->listedSize != 0 ? photo->listedSize : photo->bytes.size()));
                data->append(40, '\0');
                text(*data, photo->name);
                text(*data, "20240301T101112");
                text(*data, "20240301T101112");
                text(*data, {});
                return 0x2001;
            }
            case kLegacyObject: {
                const Photo* photo = find(parameter(0));
                if (photo == nullptr) return 0x2009;
                *data = photo->bytes;
                return 0x2001;
            }
            default: return 0x2001;
        }
    }

    QByteArray deviceInfo() const {
        QByteArray d;
        u16(d, 100);
        u32(d, 17);
        u16(d, 100);
        text(d, "Sony");
        u16(d, 0);
        std::vector<quint16> operations = {0x1001, 0x1002, 0x1003, 0x9201, 0x9202, 0x9209};
        if (photoOperations) {
            for (const quint16 op : legacy ? std::vector<quint16>{0x9212, 0x1004, 0x1007, 0x1008, 0x1009, 0x100a}
                                           : std::vector<quint16>{0x923b, 0x923c, 0x923d, 0x923e}) operations.push_back(op);
        }
        u32(d, static_cast<quint32>(operations.size()));
        for (const quint16 op : operations) u16(d, op);
        for (int i = 0; i < 4; ++i) u32(d, 0);
        text(d, "Sony Corporation");
        text(d, "ILCE-7M4");
        text(d, "2.00");
        text(d, serial);
        return d;
    }

    static QByteArray entry(const Photo& photo) {
        QByteArray d;
        u32(d, 0);
        u32(d, photo.content);
        d.append(20, '\0');
        u64(d, photo.createdMs);
        d.append(36, '\0');
        u32(d, 0);
        u32(d, 1);
        u32(d, 1);
        const QByteArray path = "100MSDCF/" + photo.name + '\0';
        u32(d, static_cast<quint32>(path.size()));
        d += path;
        u32(d, 0);
        u64(d, photo.listedSize != 0 ? photo.listedSize : static_cast<quint64>(photo.bytes.size()));
        d.append(32, '\0');
        for (int i = 0; i < 3; ++i) u32(d, 0);
        return d;
    }

    int listener_ = -1;
    quint16 port_ = 0;
    std::atomic<bool> stopping_{false};
    std::list<int> open_, events_;
    std::list<std::thread> workers_;
    std::thread acceptor_;
};
