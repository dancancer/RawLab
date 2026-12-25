#pragma once

#include "Bridge/AiDenoise/AiDenoiseCore.h"
#include "Bridge/AiDenoise/AiModelCatalog.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSemaphore>
#include <QTcpServer>
#include <QTcpSocket>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include <zlib.h>

namespace ai_test {

inline QString sha256(const QByteArray& data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

inline QString fixture(const char* name) {
    return QDir::cleanPath(QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/") + QString::fromLatin1(name));
}

inline bool writeFile(const QString& path, const QByteArray& data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

struct TarMember {
    QByteArray path;
    QByteArray data{};
    char type = '0';
    QByteArray linkTarget{};
    qint64 declaredSize = -1;  // 大于等于 0 时写进头部，用来制造大小不符
};

inline QByteArray tarHeader(const TarMember& member) {
    QByteArray block(512, '\0');
    const auto put = [&block](int offset, const QByteArray& value) { block.replace(offset, value.size(), value); };
    const auto octal = [](qint64 value, int width) {
        return QByteArray::number(value, 8).rightJustified(width - 1, '0') + '\0';
    };
    put(0, member.path.left(100));
    put(100, octal(0644, 8));
    put(108, octal(0, 8));
    put(116, octal(0, 8));
    put(124, octal(member.declaredSize >= 0 ? member.declaredSize : member.data.size(), 12));
    put(136, octal(0, 12));
    put(148, QByteArray(8, ' '));
    block[156] = member.type;
    put(157, member.linkTarget.left(100));
    put(257, QByteArray("ustar\0" "00", 8));
    unsigned sum = 0;
    for (const char c : block) sum += static_cast<unsigned char>(c);
    put(148, QByteArray::number(sum, 8).rightJustified(6, '0') + '\0' + ' ');
    return block;
}

inline QByteArray tarStream(const std::vector<TarMember>& members, bool terminate = true) {
    QByteArray out;
    for (const TarMember& member : members) {
        out += tarHeader(member);
        out += member.data;
        out += QByteArray((512 - member.data.size() % 512) % 512, '\0');
    }
    if (terminate) out += QByteArray(1024, '\0');
    return out;
}

inline QByteArray gzip(const QByteArray& data) {
    z_stream stream{};
    if (deflateInit2(&stream, 6, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return {};
    QByteArray out(static_cast<qsizetype>(deflateBound(&stream, static_cast<uLong>(data.size()))) + 64, '\0');
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.constData()));
    stream.avail_in = static_cast<uInt>(data.size());
    stream.next_out = reinterpret_cast<Bytef*>(out.data());
    stream.avail_out = static_cast<uInt>(out.size());
    deflate(&stream, Z_FINISH);
    out.truncate(static_cast<qsizetype>(stream.total_out));
    deflateEnd(&stream);
    return out;
}

// 与真实模型包同构的小包：成员和目录结构一致，内容换成几 KB 的占位数据。
struct ModelPackage {
    QByteArray platform;
    std::vector<TarMember> members;
    QByteArray archive;

    explicit ModelPackage(const QByteArray& salt = "v2", const QByteArray& catalogKey = rawlab::kLinuxAiModelPlatform)
        : platform(catalogKey) {
        const auto weights = [&salt](const char* name) { return (QByteArray(name) + salt).repeated(700); };
        if (platform != rawlab::kLinuxAiModelPlatform) {
            members = {
                {"BiRefNet-LICENSE.txt", "BiRefNet license text " + salt},
                {"BiRefNet-NOTICE.txt", "BiRefNet notice text " + salt},
                {"manifest.json", "{\"key\":\"" + platform + "\",\"salt\":\"" + salt + "\"}"},
                {"model.onnx", weights("subject")},
            };
            archive = gzip(tarStream(members));
            return;
        }
        members = {
            {"Ansel-LICENSE.txt", "Ansel license text " + salt},
            {"DualDn-LICENSE.txt", "DualDn license text " + salt},
            {"NAFNet-LICENSE.txt", "NAFNet license text " + salt},
            {"ansel_coarse_bayer.onnx", weights("bayer")},
            {"ansel_coarse_xtrans.onnx", weights("xtrans")},
            {"ansel_fine.onnx", weights("fine")},
            {"blind_rgb.onnx", weights("rgb")},
            {"manifest.json", "{\"salt\":\"" + salt + "\"}"},
            {"raw.onnx", weights("raw")},
        };
        archive = gzip(tarStream(members));
    }

    QByteArray member(const char* path) const {
        for (const TarMember& m : members) if (m.path == path) return m.data;
        return {};
    }

    QByteArray catalog(const QString& url) const {
        QJsonArray entries;
        qint64 unpacked = 0;
        for (const TarMember& m : members) {
            entries.append(QJsonObject{
                {QStringLiteral("path"), QString::fromLatin1(m.path)},
                {QStringLiteral("kind"), QStringLiteral("file")},
                {QStringLiteral("bytes"), static_cast<qint64>(m.data.size())},
                {QStringLiteral("sha256"), sha256(m.data)},
            });
            unpacked += m.data.size();
        }
        const QJsonObject entry{
            {QStringLiteral("schemaVersion"), 1},
            {QStringLiteral("platform"), QString::fromLatin1(platform)},
            {QStringLiteral("url"), url},
            {QStringLiteral("archiveName"), QStringLiteral("test-models.tar.gz")},
            {QStringLiteral("archiveSha256"), sha256(archive)},
            {QStringLiteral("archiveBytes"), static_cast<qint64>(archive.size())},
            {QStringLiteral("manifestSha256"), sha256(member("manifest.json"))},
            {QStringLiteral("unpackedBytes"), unpacked},
            {QStringLiteral("entries"), entries},
        };
        return QJsonDocument(QJsonObject{
            {QStringLiteral("schemaVersion"), 1},
            {QStringLiteral("platforms"), QJsonObject{{QString::fromLatin1(platform), entry}}},
        }).toJson();
    }

    rawlab::AiModelDescriptor descriptor(const QString& url = QStringLiteral("https://example.invalid/test-models.tar.gz")) const {
        QString error;
        auto out = rawlab::resolveAiModelDescriptor(catalog(url), true, &error, platform.constData());
        if (!out) qFatal("invalid test catalog: %s", qPrintable(error));
        return *out;
    }
};

inline bool installPackage(const ModelPackage& package, const QString& directory) {
    if (!QDir().mkpath(directory)) return false;
    for (const TarMember& member : package.members) {
        if (!writeFile(directory + QLatin1Char('/') + QString::fromLatin1(member.path), member.data)) return false;
    }
    return true;
}

// 本机 HTTP 服务器：按设定的响应逐个应答，可在发出一部分后停住，用来测试取消和超时。
class LoopbackServer {
public:
    struct Response {
        int status = 200;
        QByteArray body{};
        QByteArray location{};
        bool sendLength = true;
        qsizetype stallAfter = -1;
        bool hangUp = false;  // 发出 stallAfter 个字节后断开，而不是停住
        bool ranges = false;  // 按 Range 请求头从中间接着给
    };

    explicit LoopbackServer(Response response) : response_(std::move(response)) {
        server_.listen(QHostAddress::LocalHost);
        QObject::connect(&server_, &QTcpServer::newConnection, &server_, [this] {
            QTcpSocket* socket = server_.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                request_ += socket->readAll();
                if (!request_.contains("\r\n\r\n")) return;
                ++requests_;
                lastRequest_ = std::exchange(request_, {});
                Response response = response_;
                QByteArray range;
                if (const qsizetype at = lastRequest_.toLower().indexOf("range: bytes="); response.ranges && at >= 0) {
                    const qsizetype from = lastRequest_.mid(at + 13, lastRequest_.indexOf('-', at + 13) - at - 13).toLongLong();
                    range = "Content-Range: bytes " + QByteArray::number(from) + '-' +
                            QByteArray::number(response.body.size() - 1) + '/' + QByteArray::number(response.body.size()) + "\r\n";
                    response.body.remove(0, from);
                    response.status = 206;
                }
                QByteArray head = "HTTP/1.1 " + QByteArray::number(response.status) + " Test\r\nConnection: close\r\n" + range;
                if (response.sendLength) head += "Content-Length: " + QByteArray::number(response.body.size()) + "\r\n";
                if (!response.location.isEmpty()) head += "Location: " + response.location + "\r\n";
                socket->write(head + "\r\n");
                if (response.stallAfter >= 0) {
                    socket->write(response.body.left(response.stallAfter));
                    if (response.hangUp) socket->disconnectFromHost();
                    return;
                }
                socket->write(response.body);
                socket->disconnectFromHost();
            });
        });
    }

    QString url() const { return QStringLiteral("http://127.0.0.1:%1/test-models.tar.gz").arg(server_.serverPort()); }
    int requests() const { return requests_; }
    QByteArray lastRequest() const { return lastRequest_; }

private:
    Response response_;
    QTcpServer server_;
    QByteArray request_;
    QByteArray lastRequest_;
    int requests_ = 0;
};

// 不需要显卡和模型的核心替身，可以让处理停在中途，直到测试放行或取消。
class FakeAiCore final : public rawlab::AiDenoiseCore {
public:
    rawlab::AiCapability capability;
    std::function<rawlab::AiPrepareResult(const rawlab::AiPrepareRequest&, const rawlab::AiPrepareProgress&)> onPrepare;
    std::function<void()> onProbe;

    FakeAiCore() {
        capability.built = true;
        capability.hardware = true;
        rawlab::AiDevice device;
        device.id = QStringLiteral("gpu-0");
        device.name = QStringLiteral("Test GPU 9000");
        device.available = true;
        capability.inventory.devices = {device};
        capability.inventory.recommendedId = device.id;
    }

    rawlab::AiCapability probe() override {
        ++probes;
        if (onProbe) onProbe();
        return capability;
    }

    rawlab::AiPrepareResult prepare(const rawlab::AiPrepareRequest& request, const rawlab::AiPrepareProgress& progress) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            requests_.push_back(request);
        }
        if (onPrepare) return onPrepare(request, progress);
        return {rawlab::AiPrepareResult::Status::Ready, {}};
    }

    std::vector<rawlab::AiPrepareRequest> requests() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return requests_;
    }

    std::atomic<int> probes{0};

private:
    mutable std::mutex mutex_;
    std::vector<rawlab::AiPrepareRequest> requests_;
};

// 处理停在第一步，直到测试放行；取消时按核心的约定返回。
struct HeldPrepare {
    // 用例结束时后台线程可能还没退出处理，所以状态由回调一起持有。
    struct State {
        QSemaphore proceed;
        std::atomic<int> cancelled{0};
    };
    std::shared_ptr<State> state = std::make_shared<State>();
    QSemaphore& proceed = state->proceed;
    std::atomic<int>& cancelled = state->cancelled;

    void install(FakeAiCore& core) {
        core.onPrepare = [state = state](const rawlab::AiPrepareRequest&, const rawlab::AiPrepareProgress& progress) {
            while (progress(2, 3u, 8u)) {
                if (state->proceed.tryAcquire(1, 5)) return rawlab::AiPrepareResult{rawlab::AiPrepareResult::Status::Ready, {}};
            }
            ++state->cancelled;
            return rawlab::AiPrepareResult{rawlab::AiPrepareResult::Status::Cancelled, {}};
        };
    }
};

}  // namespace ai_test
