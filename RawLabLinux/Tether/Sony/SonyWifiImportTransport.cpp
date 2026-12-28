#include "SonyWifiImportTransport.h"

#include "sony2fuji_c.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>
#include <cstring>
#include <thread>

namespace rawlab {
namespace {

constexpr int kReconnectAttempts = 3;
constexpr int kMaxPreviewFailures = 3;
constexpr std::chrono::milliseconds kReconnectPause{1000};
constexpr std::chrono::milliseconds kFinishTimeout{1500};

bool isPermitted(const QString& host, bool allowLoopback) {
    return sony2fuji_sony_ssh_is_permitted_host_ipv4(host.toUtf8().constData(), allowLoopback ? 1 : 0) != 0;
}

// 同一张卡可以有几张同名照片，folder 用来区分它们。
QString folderOf(const SonyAsset& asset) {
    return QStringLiteral("slot%1/%2/%3").arg(asset.slot).arg(asset.content).arg(asset.file);
}

bool samePhoto(const SonyAsset& asset, const CardPhoto& photo) {
    return asset.name == photo.name && asset.size == photo.size && asset.modifiedEpochSec == photo.modifiedEpochSec &&
        photo.folder.startsWith(QStringLiteral("slot%1/").arg(asset.slot));
}

}  // namespace

QStringList sonyCameraHostCandidates(const QByteArray& routeTable, const std::function<bool(const QString&)>& isWireless) {
    QStringList wireless, others;
    for (const QByteArray& line : routeTable.split('\n').mid(1)) {
        const QList<QByteArray> fields = line.simplified().split(' ');
        if (fields.size() < 8) continue;
        // 地址是按本机字节序打印的网络序整数。
        const auto address = [&fields](int index) { return qFromBigEndian(fields[index].toUInt(nullptr, 16)); };
        const quint32 destination = address(1), gateway = address(2), mask = address(7);
        // 相机热点常被系统设成“不作默认路由”，这时网段里的第一个地址就是相机。
        const quint32 candidate = gateway != 0 ? gateway : destination != 0 ? (destination & mask) + 1 : 0;
        const QString host = QHostAddress(candidate).toString();
        if (candidate == 0 || !isPermitted(host, false)) continue;
        if (isWireless(QString::fromLatin1(fields[0]))) wireless.append(host);
        else if (gateway != 0) others.append(host);
    }
    QStringList hosts = wireless + others;
    hosts.removeDuplicates();
    return hosts;
}

SonyWifiImportTransport::SonyWifiImportTransport(Options options, std::shared_ptr<SonyAccessStore> access)
    : options_(std::move(options)), access_(std::move(access)), tunnel_(options_.ssh) {}

SonyWifiImportTransport::~SonyWifiImportTransport() { close(); }

CameraError SonyWifiImportTransport::enumerate(std::vector<CameraPort>* ports) {
    ports->clear();
    QFile routes(options_.routeTable);
    if (!routes.open(QIODevice::ReadOnly)) return {};
    const auto isWireless = [](const QString& interface) {
        return QFileInfo::exists(QStringLiteral("/sys/class/net/%1/wireless").arg(interface));
    };
    for (const QString& host : sonyCameraHostCandidates(routes.readAll(), isWireless)) ports->push_back({{}, host});
    return {};
}

SonyPtpipConnection::ClientId SonyWifiImportTransport::clientId() {
    QFile file(options_.clientIdFile);
    QUuid id = file.open(QIODevice::ReadOnly) ? QUuid::fromString(QString::fromLatin1(file.read(64)).trimmed()) : QUuid();
    if (id.isNull()) {
        id = QUuid::createUuid();
        (void)QDir().mkpath(QFileInfo(options_.clientIdFile).absolutePath());
        QSaveFile created(options_.clientIdFile);
        if (created.open(QIODevice::WriteOnly)) {
            created.write(id.toByteArray(QUuid::WithoutBraces) + '\n');
            (void)created.commit();
        }
    }
    SonyPtpipConnection::ClientId bytes;
    std::memcpy(bytes.data(), id.toRfc4122().constData(), bytes.size());
    return bytes;
}

CameraError SonyWifiImportTransport::dial(const QString& socketPath, CameraInfo* info) {
    listed_ = false;
    connection_ = std::make_unique<SonyPtpipConnection>(
        SonyPtpipConnection::Endpoint{host_, options_.port, socketPath}, clientId(), options_.timing, abort_);
    return connection_->open(info);
}

CameraError SonyWifiImportTransport::openDirect(CameraInfo* info) { return dial({}, info); }

CameraError SonyWifiImportTransport::openThroughSsh(const SonyLogin& login, CameraInfo* info) {
    if (CameraError error = tunnel_.open(host_, login, *abort_)) return error;
    return dial(tunnel_.socketPath(), info);
}

CameraError SonyWifiImportTransport::askToConfirm(const SonyHostKey& key, const QVector<SonyLogin>& known) const {
    const auto match = std::find_if(known.begin(), known.end(), [&key](const SonyLogin& login) {
        return SonySshTunnel::fingerprintsMatch(login.fingerprint, key.fingerprint);
    });
    CameraAccessPrompt prompt{match != known.end() ? match->user : QString(), key.fingerprint, key.type, false, false};
    prompt.changed = match == known.end() && !known.isEmpty();
    return {CameraErrorCode::AccessAuthRequired, QStringLiteral("access authentication"), std::nullopt, prompt};
}

// 顺序与 iOS、Android 一致：记住过的相机先核对密钥再登录；没记住的先直连，
// 连不上而对方开着 SSH 时，请用户核对指纹并输入凭据。密钥与确认过的不同就停下来，绝不发送密码。
CameraError SonyWifiImportTransport::open(const CameraPort& port, CaptureTarget, CameraInfo* info,
                                          std::shared_ptr<const std::atomic<bool>> cancelled) {
    close();
    const QString host = port.path.trimmed();
    if (!isPermitted(host, options_.allowLoopback)) return {CameraErrorCode::AddressNotAllowed, host};
    host_ = host;
    abort_ = std::move(cancelled);
    const std::atomic<bool>& abort = *abort_;
    previewFailures_ = 0;

    const auto fresh = access_->submitted(host);
    QVector<SonyLogin> known = access_->known(host);
    if (fresh || !known.isEmpty()) {
        SonyHostKey key;
        CameraError error = tunnel_.probe(host, &key, abort);
        if (error.code == CameraErrorCode::Cancelled) return error;
        if (!error) {
            // 刚提交的登录信息只对用户当时看到的那个指纹有效。
            const QVector<SonyLogin> candidates = fresh ? QVector<SonyLogin>{*fresh} : known;
            const auto match = std::find_if(candidates.begin(), candidates.end(), [&key](const SonyLogin& login) {
                return !login.password.isEmpty() && SonySshTunnel::fingerprintsMatch(login.fingerprint, key.fingerprint);
            });
            if (match == candidates.end()) return askToConfirm(key, candidates);
            error = openThroughSsh(*match, info);
            if (error.access && error.access->rejected) access_->rejectPassword(host);
            if (error.access && error.access->changed && !tunnel_.probe(host, &key, abort)) {
                // 核对之后密钥又变了，把现在的指纹交给用户重新核对。
                error.access->fingerprint = key.fingerprint;
                error.access->keyType = key.type;
            }
            if (error) {
                tunnel_.close();
                return error;
            }
            login_ = *match;
            access_->remember(host, *match);
            serial_ = info->serial;
            return {};
        }
        if (fresh) return error;
    }

    const CameraError direct = openDirect(info);
    serial_ = info->serial;
    if (!direct || direct.code == CameraErrorCode::Cancelled || direct.code == CameraErrorCode::NotSupported) return direct;
    SonyHostKey key;
    const CameraError probe = tunnel_.probe(host, &key, abort);
    if (!probe) return askToConfirm(key, known);
    return probe.code == CameraErrorCode::Cancelled || probe.code == CameraErrorCode::SshClientMissing ? probe : direct;
}

void SonyWifiImportTransport::close() {
    if (connection_) connection_->finish(kFinishTimeout);
    connection_.reset();
    tunnel_.close();
    login_.reset();
    listing_.clear();
    listed_ = false;
    host_.clear();
}

// 取消一张照片、协议出错或 Wi-Fi 短暂中断后连接已经作废，用同样的方式重新建立。
CameraError SonyWifiImportTransport::ensureConnected() {
    if (connection_ && connection_->alive()) return {};
    if (host_.isEmpty()) return {CameraErrorCode::WrongState, QStringLiteral("not connected")};
    CameraError error;
    for (int attempt = 0; attempt < kReconnectAttempts; ++attempt) {
        // 相机同一时间只接受一个连接，刚断开时可能还没准备好。
        for (auto left = attempt == 0 ? std::chrono::milliseconds(0) : kReconnectPause; left.count() > 0 && !abort_->load(); left -= std::chrono::milliseconds(50)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (abort_->load(std::memory_order_acquire)) return {CameraErrorCode::Cancelled, {}};
        CameraInfo info;
        if (login_ && !tunnel_.alive()) {
            SonyHostKey key;
            error = tunnel_.probe(host_, &key, *abort_);
            if (!error) error = openThroughSsh(*login_, &info);
        } else {
            error = dial(login_ ? tunnel_.socketPath() : QString(), &info);
        }
        if (!error && info.serial != serial_) error = {CameraErrorCode::NoCamera, QStringLiteral("a different camera answered")};
        if (!error || error.code == CameraErrorCode::Cancelled) return error;
        connection_.reset();
    }
    return {CameraErrorCode::ConnectionLost, error.detail};
}

CameraError SonyWifiImportTransport::listCard(std::vector<CardPhoto>* photos, const std::atomic<bool>& cancel) {
    photos->clear();
    if (CameraError error = ensureConnected()) return error;
    if (CameraError error = connection_->list(&listing_, cancel)) return error;
    listed_ = true;
    for (const SonyAsset& asset : listing_) photos->push_back({folderOf(asset), asset.name, asset.size, asset.modifiedEpochSec});
    return {};
}

// 相机不提供分段读取，重复导入只能整张下载后按摘要去重。
CameraError SonyWifiImportTransport::readCard(const CardPhoto&, quint64, char*, size_t) {
    return {CameraErrorCode::NotSupported, QStringLiteral("no ranged reads over Wi-Fi")};
}

// 照片的编号只在一次连接内有效。重连后先重新列一遍，再按文件名、大小和时间找回同一张。
CameraError SonyWifiImportTransport::find(const CardPhoto& photo, SonyAsset* asset, const std::atomic<bool>& cancel) {
    if (CameraError error = ensureConnected()) return error;
    if (!listed_) {
        if (CameraError error = connection_->list(&listing_, cancel)) return error;
        listed_ = true;
    }
    const SonyAsset* found = nullptr;
    int matches = 0;
    for (const SonyAsset& candidate : listing_) {
        if (!samePhoto(candidate, photo)) continue;
        if (folderOf(candidate) == photo.folder) {
            *asset = candidate;
            return {};
        }
        found = &candidate;
        ++matches;
    }
    if (matches != 1) return {CameraErrorCode::CameraFault, QStringLiteral("%1 is no longer on the card").arg(photo.name)};
    *asset = *found;
    return {};
}

CameraError SonyWifiImportTransport::download(const CapturedPhoto& photo, const ByteSink& sink, const Progress& progress,
                                              const std::atomic<bool>& abort) {
    const auto* card = std::get_if<CardPhoto>(&photo);
    if (card == nullptr) return {CameraErrorCode::NotSupported, QStringLiteral("no camera memory over Wi-Fi")};
    SonyAsset asset;
    if (CameraError error = find(*card, &asset, abort)) return error;
    return connection_->download(asset, sink, progress, abort);
}

CameraError SonyWifiImportTransport::cardPreview(const CardPhoto& photo, bool large, QByteArray* jpeg, const std::atomic<bool>& abort) {
    // 每次失败都要重连。这台相机给不出预览时不再反复尝试，照片仍可按文件名导入。
    if (previewFailures_ >= kMaxPreviewFailures) return {CameraErrorCode::NotSupported, QStringLiteral("previews unavailable")};
    SonyAsset asset;
    if (CameraError error = find(photo, &asset, abort)) return error;
    CameraError error = connection_->preview(asset, large, jpeg, abort);
    if (!error) previewFailures_ = 0;
    else if (error.code != CameraErrorCode::Cancelled) ++previewFailures_;
    // 真的断线会在下一次操作重连失败时报告，不能因为一张缩略图就结束连接。
    if (error.code == CameraErrorCode::ConnectionLost) error.code = CameraErrorCode::CameraFault;
    return error;
}

CameraError SonyWifiImportTransport::pressShutter() { return {CameraErrorCode::NotSupported, QStringLiteral("import only")}; }
CameraError SonyWifiImportTransport::previewFrame(QByteArray*) { return {CameraErrorCode::NotSupported, QStringLiteral("import only")}; }

// 没有拍摄可取，借这个轮询保活和发现断线。
CameraError SonyWifiImportTransport::nextCapture(int timeoutMs, std::optional<CapturedPhoto>* photo) {
    photo->reset();
    if (CameraError error = ensureConnected()) return error;
    const CameraError error = connection_->idle(timeoutMs);
    if (error.code != CameraErrorCode::ConnectionLost) return error;
    // Wi-Fi 短暂中断很常见，先试着接上，接不上才算断线。
    return ensureConnected();
}

}  // namespace rawlab
