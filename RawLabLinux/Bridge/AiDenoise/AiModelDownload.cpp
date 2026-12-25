#include "AiModelDownload.h"
#include "../SystemProxyFactory.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>

#include <cerrno>
#include <memory>

namespace rawlab {
namespace {

constexpr qint64 kReadBufferBytes = 4 * 1024 * 1024;
constexpr uint64_t kProgressStepBytes = 256u * 1024u;
constexpr int kProgressStepMs = 100;
constexpr int kCancelPollMs = 50;

bool isAllowedUrl(const QUrl& url, bool allowLoopbackHttp) {
    if (url.host().isEmpty()) return false;
    if (url.scheme() == QStringLiteral("https")) return true;
    return allowLoopbackHttp && url.scheme() == QStringLiteral("http") &&
           (url.host() == QStringLiteral("127.0.0.1") || url.host() == QStringLiteral("localhost") ||
            url.host() == QStringLiteral("::1"));
}

AiModelErrorCode networkErrorCode(QNetworkReply::NetworkError error) {
    switch (error) {
        case QNetworkReply::OperationCanceledError:  // 未取消却被中止，只可能是空闲超时
        case QNetworkReply::TimeoutError:
        case QNetworkReply::ProxyTimeoutError:
            return AiModelErrorCode::NetworkTimeout;
        default:
            return AiModelErrorCode::NetworkUnavailable;
    }
}

class DownloadJob {
public:
    DownloadJob(
        const AiModelDescriptor& descriptor,
        const QString& partPath,
        const AiModelDownloadOptions& options,
        const std::atomic<bool>& cancelled,
        const std::function<void(uint64_t)>& onProgress
    ) : descriptor_(descriptor), options_(options), cancelled_(cancelled), onProgress_(onProgress), file_(partPath) {}

    AiModelResult run() {
        if (cancelled_.load(std::memory_order_acquire)) return aiModelFailure(AiModelErrorCode::Cancelled);
        if (!isAllowedUrl(descriptor_.url, options_.allowLoopbackHttp)) return aiModelFailure(AiModelErrorCode::InsecureUrl);
        if (options_.resume) dropUnusablePart();
        if (!file_.open(QIODevice::WriteOnly | (options_.resume ? QIODevice::Append : QIODevice::NewOnly),
                        QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
            return fileFailure();
        }
        received_ = static_cast<uint64_t>(file_.size());
        if (received_ == descriptor_.archiveBytes) return std::nullopt;

        QNetworkAccessManager manager;
        manager.setProxyFactory(new SystemProxyFactory);
        QNetworkRequest request(descriptor_.url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
        request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
        request.setMaximumRedirectsAllowed(5);
        // 压缩包必须原样落盘；默认的自动解压会让字节数对不上。
        request.setRawHeader("Accept-Encoding", "identity");
        if (received_ > 0u) request.setRawHeader("Range", "bytes=" + QByteArray::number(received_) + '-');
        request.setTransferTimeout(options_.inactivityTimeoutMs);
        reply_.reset(manager.get(request));
        reply_->setReadBufferSize(kReadBufferBytes);

        QEventLoop loop;
        QTimer cancelPoll;
        QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [this] {
            if (cancelled_.load(std::memory_order_acquire)) stop(aiModelFailure(AiModelErrorCode::Cancelled));
            reportProgress();  // 网络停顿时也要把已收到的字节数显示出来
        });
        QObject::connect(reply_.get(), &QNetworkReply::redirected, &loop, [this](const QUrl& target) {
            if (isAllowedUrl(target, options_.allowLoopbackHttp)) emit reply_->redirectAllowed();
            else stop(aiModelFailure(AiModelErrorCode::InsecureUrl));
        });
        QObject::connect(reply_.get(), &QNetworkReply::metaDataChanged, &loop, [this] { checkHeaders(); });
        QObject::connect(reply_.get(), &QNetworkReply::readyRead, &loop, [this] { drain(); });
        QObject::connect(reply_.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
        sinceReport_.start();
        cancelPoll.start(kCancelPollMs);
        if (!reply_->isFinished()) loop.exec();
        const AiModelResult result = finish();
        reply_.reset();
        return result;
    }

private:
    AiModelResult fileFailure() const {
        return aiModelFailure(
            file_.error() == QFileDevice::ResourceError || errno == ENOSPC || errno == EDQUOT
                ? AiModelErrorCode::DiskFull : AiModelErrorCode::FileSystem,
            file_.errorString()
        );
    }

    void stop(const AiModelResult& failure) {
        if (!failure_) failure_ = failure;
        reply_->abort();
    }

    // 上次的内容若是链接，或比整个包还大，不能接在后面写。
    void dropUnusablePart() {
        const QFileInfo part(file_.fileName());
        if (part.isSymLink() || static_cast<uint64_t>(part.size()) > descriptor_.archiveBytes) (void)file_.remove();
    }

    void checkHeaders() {
        if (failure_ || headersAccepted_) return;
        const int status = reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 0 || (status >= 300 && status < 400)) return;
        const bool resuming = received_ > 0u;
        if (resuming && (status == 206 || status == 416)) {
            const QByteArray expected = "bytes " + QByteArray::number(received_) + '-';
            // 接不上的内容留着没有用，按大小不符处理，删掉重来。
            if (status == 416 || !reply_->rawHeader("Content-Range").startsWith(expected)) {
                stop(aiModelFailure(AiModelErrorCode::ArchiveSizeMismatch));
                return;
            }
        } else if (status != 200) {
            AiModelError error;
            error.code = AiModelErrorCode::HttpStatus;
            error.httpStatus = status;
            stop(error);
            return;
        } else if (resuming) {
            // 服务器不支持从中间接着给，从头开始。
            if (!file_.resize(0)) {
                stop(fileFailure());
                return;
            }
            received_ = 0u;
        }
        headersAccepted_ = true;
        const QVariant length = reply_->header(QNetworkRequest::ContentLengthHeader);
        if (length.isValid() && length.toULongLong() != descriptor_.archiveBytes - received_) {
            stop(aiModelFailure(AiModelErrorCode::ArchiveSizeMismatch));
        }
    }

    void drain() {
        checkHeaders();
        while (!failure_ && reply_->bytesAvailable() > 0) {
            const QByteArray chunk = reply_->read(kReadBufferBytes);
            if (received_ + static_cast<uint64_t>(chunk.size()) > descriptor_.archiveBytes) {
                stop(aiModelFailure(AiModelErrorCode::ArchiveSizeMismatch));
                return;
            }
            if (file_.write(chunk) != chunk.size()) {
                stop(fileFailure());
                return;
            }
            received_ += static_cast<uint64_t>(chunk.size());
        }
        reportProgress();
    }

    void reportProgress() {
        if (failure_ || received_ == reported_) return;
        if (received_ == descriptor_.archiveBytes || received_ - reported_ >= kProgressStepBytes ||
            sinceReport_.elapsed() >= kProgressStepMs) {
            reported_ = received_;
            sinceReport_.restart();
            onProgress_(received_);
        }
    }

    AiModelResult finish() {
        if (!failure_ && reply_->error() == QNetworkReply::NoError) drain();
        else checkHeaders();
        if (failure_) return failure_;
        if (reply_->error() != QNetworkReply::NoError) {
            return aiModelFailure(networkErrorCode(reply_->error()), reply_->errorString());
        }
        if (received_ != descriptor_.archiveBytes) return aiModelFailure(AiModelErrorCode::ArchiveSizeMismatch);
        if (!file_.flush()) return fileFailure();
        file_.close();
        return std::nullopt;
    }

    const AiModelDescriptor& descriptor_;
    const AiModelDownloadOptions& options_;
    const std::atomic<bool>& cancelled_;
    const std::function<void(uint64_t)>& onProgress_;
    QFile file_;
    std::unique_ptr<QNetworkReply> reply_;
    AiModelResult failure_;
    QElapsedTimer sinceReport_;
    uint64_t received_ = 0u;
    uint64_t reported_ = 0u;
    bool headersAccepted_ = false;
};

}  // namespace

AiModelResult downloadAiModelArchive(
    const AiModelDescriptor& descriptor,
    const QString& partPath,
    const AiModelDownloadOptions& options,
    const std::atomic<bool>& cancelled,
    const std::function<void(uint64_t completedBytes)>& onProgress
) {
    return DownloadJob(descriptor, partPath, options, cancelled, onProgress).run();
}

}  // namespace rawlab
