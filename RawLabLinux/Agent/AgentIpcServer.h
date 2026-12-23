#pragma once

#include "AgentProtocolTypes.h"

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QSocketNotifier>
#include <QString>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>

namespace rawlab {

class AgentIpcServer : public QObject {
    Q_OBJECT

public:
    static constexpr size_t kMaxFrameBytes = 16u * 1024u * 1024u;
    static constexpr size_t kMaxWriteBufferBytes = 32u * 1024u * 1024u;
    static constexpr int kMinTokenLength = 32;

    using RpcReplyFn = std::function<void(const QJsonObject& result, const QJsonObject* errorObj)>;
    using RpcDispatchFn = std::function<void(const QString& method, const QJsonObject& params, RpcReplyFn reply)>;

    explicit AgentIpcServer(QObject* parent = nullptr);
    ~AgentIpcServer() override;

    AgentIpcServer(const AgentIpcServer&) = delete;
    AgentIpcServer& operator=(const AgentIpcServer&) = delete;

    static QString defaultIpcDir(const QString& overrideDir = {});
    static QString generateWindowId();
    static QString generateBearerToken();
    static bool timingSafeEqual(const QByteArray& a, const QByteArray& b) noexcept;
    static bool isValidWindowId(const QString& windowId);

    void setRpcDispatcher(RpcDispatchFn dispatcher);

    bool start(
        const QString& windowId,
        const QString& ipcDirOverride = {},
        const QString& activePhotoPath = {},
        bool markAsActive = true,
        QString* errorOut = nullptr
    );
    void stop();

    bool isRunning() const noexcept { return listenFd_ >= 0; }
    QString windowId() const { return windowId_; }
    QString directoryPath() const { return directoryPath_; }
    QString socketPath() const { return socketPath_; }
    QString discoveryFilePath() const { return discoveryFilePath_; }
    QString activeFilePath() const { return activeFilePath_; }
    QString bearerToken() const { return bearerToken_; }
    qint64 startedAtMs() const noexcept { return startedAtMs_; }

    void updateActivePhotoPath(const QString& photoPath, bool markActive = false);
    void markWindowActive();

private:
    struct ClientConnection {
        int fd = -1;
        uint64_t connId = 0u;
        std::unique_ptr<QSocketNotifier> readNotifier;
        std::unique_ptr<QSocketNotifier> writeNotifier;
        QByteArray readBuffer;
        QByteArray writeBuffer;
        bool inFlight = false;
        bool dispatching = false;
        bool peerClosed = false;
    };

    bool ensureSecureDirectory(const QString& dirPath, QString* errorOut);
    void sweepStaleFiles();
    bool writeDiscoveryFiles(bool markActive, QString* errorOut);
    bool writeAtomicSecureFile(const QByteArray& data, const QString& destPath, QString* errorOut);
    static bool isProcessAlive(qint64 pid) noexcept;
    static bool readRegularJsonFile(const QString& path, QJsonObject& outObj);

    void onIncomingConnection();
    void onClientReadable(uint64_t connId);
    void onClientWritable(uint64_t connId);
    void processNextLines(uint64_t connId);
    void dispatchFrameLine(uint64_t connId, const QByteArray& line);
    void sendJsonResponse(uint64_t connId, const QJsonValue& reqId, const QJsonObject* resultObj, const QJsonObject* errorObj);
    void enqueueWrite(uint64_t connId, const QByteArray& framedLine);
    void maybeCloseDrainedClient(uint64_t connId);
    void closeClient(uint64_t connId);

    RpcDispatchFn dispatcher_;
    int listenFd_ = -1;
    std::unique_ptr<QSocketNotifier> listenNotifier_;
    uint64_t nextConnId_ = 1u;
    std::unordered_map<uint64_t, std::unique_ptr<ClientConnection>> clients_;

    QString windowId_;
    QString directoryPath_;
    QString socketPath_;
    QString discoveryFilePath_;
    QString activeFilePath_;
    QString bearerToken_;
    QString activePhotoPath_;
    qint64 startedAtMs_ = 0;
};

}  // namespace rawlab
