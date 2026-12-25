#include "CameraTetherSession.h"

#include <QCryptographicHash>
#include <QDir>

#include <algorithm>
#include <utility>

namespace rawlab {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kMaxConsecutiveFailures = 10;
constexpr std::chrono::milliseconds kFailureBackoff{200};
const std::atomic<bool> kNeverAbort{false};

bool isConnected(CameraPhase phase) {
    switch (phase) {
        case CameraPhase::Ready:
        case CameraPhase::Listing:
        case CameraPhase::Importing:
        case CameraPhase::Capturing:
        case CameraPhase::HoldingCapture: return true;
        default: return false;
    }
}

bool canEnter(CameraPhase from, CameraPhase to) {
    if (from == CameraPhase::Closed) return false;
    switch (to) {
        case CameraPhase::Closed: return true;
        case CameraPhase::Scanning: return from == CameraPhase::Idle || from == CameraPhase::Lost;
        case CameraPhase::Connecting: return from == CameraPhase::Idle || from == CameraPhase::Lost;
        case CameraPhase::Idle:
            return from == CameraPhase::Scanning || from == CameraPhase::Connecting || from == CameraPhase::Lost ||
                (isConnected(from) && from != CameraPhase::HoldingCapture);
        case CameraPhase::Ready: return from == CameraPhase::Connecting || isConnected(from);
        case CameraPhase::Listing:
        case CameraPhase::Importing:
        case CameraPhase::Capturing: return from == CameraPhase::Ready;
        case CameraPhase::HoldingCapture:
        case CameraPhase::Lost: return isConnected(from) && from != to;
    }
    return false;
}

// Sony 机身选 HEIF 时，libgphoto2 仍把内存拍摄命名为 captNNNN.arw。真正的 ARW 是 TIFF 结构，
// 不会带 ftyp 盒子；不改扩展名的话这张照片在任何软件里都打不开。
QString captureName(const QString& name, const QByteArray& bytes) {
    const bool heif = bytes.size() > 12 && bytes.mid(4, 4) == "ftyp" && bytes.mid(8, 3) != "crx";
    return heif && name.endsWith(QLatin1String(".arw"), Qt::CaseInsensitive)
        ? name.chopped(4) + QStringLiteral(".hif") : name;
}

}  // namespace

CameraTetherSession::CameraTetherSession(
    std::unique_ptr<CameraTransport> transport, CameraImportStore::Locations locations, QObject* parent)
    : CameraTetherSession(std::move(transport), std::move(locations), Timing{}, parent) {}

CameraTetherSession::CameraTetherSession(
    std::unique_ptr<CameraTransport> transport, CameraImportStore::Locations locations, Timing timing, QObject* parent)
    : QObject(parent), timing_(timing), transport_(std::move(transport)),
      store_(std::make_unique<CameraImportStore>(std::move(locations))) {
    worker_ = std::thread(&CameraTetherSession::run, this);
}

CameraTetherSession::~CameraTetherSession() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        abandonHeld_ = true;
    }
    shutdown();
    worker_.join();
}

CameraTetherStatus CameraTetherSession::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return published_;
}

std::optional<CameraLiveViewFrame> CameraTetherSession::takeLiveViewFrame() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(mailbox_, std::nullopt);
}

void CameraTetherSession::enqueue(Command command) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        commands_.push_back(std::move(command));
    }
    wake_.notify_one();
}

void CameraTetherSession::recoverInterruptedImports() { enqueue([this] { recover(); }); }
void CameraTetherSession::scanCameras() { enqueue([this] { scan(); }); }
void CameraTetherSession::connectCamera(const CameraPort& port, CaptureTarget target) {
    enqueue([this, port, target, abort = currentAbort()] {
        connectTo(port, target, abort);
        emit connectFinished();
    });
}
// 同一个标志一直用到它被置位，所以被拒绝的重复连接不会换掉正在使用的那个。
std::shared_ptr<std::atomic<bool>> CameraTetherSession::currentAbort() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!connectAbort_ || connectAbort_->load(std::memory_order_acquire)) connectAbort_ = std::make_shared<std::atomic<bool>>(false);
    return connectAbort_;
}
void CameraTetherSession::disconnectCamera() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (connectAbort_) connectAbort_->store(true, std::memory_order_release);
    }
    enqueue([this] { disconnectNow(); });
}
void CameraTetherSession::listCard() { enqueue([this] { list(); }); }
void CameraTetherSession::importFromCard(const QVector<CardPhoto>& photos) {
    enqueue([this, queue = std::vector<CardPhoto>(photos.begin(), photos.end())] { startImport(queue); });
}
void CameraTetherSession::pressShutter() {
    enqueue([this, pressedAt = Clock::now()] { fireShutter(pressedAt); });
}
void CameraTetherSession::setLiveView(bool enabled) { enqueue([this, enabled] { switchLiveView(enabled); }); }

void CameraTetherSession::setImportFolder(const QString& originalsRoot) {
    enqueue([this, originalsRoot] {
        CameraImportStore::Locations locations = store_->locations();
        locations.originalsRoot = QDir(originalsRoot).absolutePath();
        store_ = std::make_unique<CameraImportStore>(std::move(locations));
    });
}

void CameraTetherSession::retryHeldCapture() {
    enqueue([this] {
        if (!held_) return reject(CameraErrorCode::WrongState, "nothing held");
        if (storeHeld()) enter(CameraPhase::Ready);
    });
}

void CameraTetherSession::discardHeldCapture() {
    enqueue([this] {
        if (!held_) return reject(CameraErrorCode::WrongState, "nothing held");
        held_.reset();
        enter(CameraPhase::Ready);
    });
}

void CameraTetherSession::cancelCardOperation() { cancelCard_.store(true, std::memory_order_release); }

void CameraTetherSession::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_.store(true, std::memory_order_release);
        cancelCard_.store(true, std::memory_order_release);
        if (connectAbort_) connectAbort_->store(true, std::memory_order_release);
    }
    wake_.notify_one();
}

void CameraTetherSession::run() {
    while (!stopping_.load(std::memory_order_acquire)) {
        if (const Command command = nextCommand()) {
            command();
        } else if (!stopping_.load(std::memory_order_acquire)) {
            tick();
        }
    }

    // 存不下的照片只在内存里，退出前再试一次，空间可能已经腾出来了；还不行就由用户决定。
    // 每次有了结果都接着收，同一次快门的另一张可能还在排队。
    if (held_ && storeHeld()) enter(CameraPhase::Ready);
    drainCaptures();
    while (held_) {
        const Command decide = heldDecision();
        if (!decide) break;
        decide();
        drainCaptures();
    }
    closeCamera();
    transport_.reset();
    enter(CameraPhase::Closed);
}

// 没有相机需要轮询时睡到有命令为止，否则只看一眼队列。
CameraTetherSession::Command CameraTetherSession::nextCommand() {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!isConnected(status_.phase) || status_.phase == CameraPhase::HoldingCapture) {
        wake_.wait(lock, [this] { return stopping_.load(std::memory_order_acquire) || !commands_.empty(); });
    }
    if (stopping_.load(std::memory_order_acquire) || commands_.empty()) return {};
    Command command = std::move(commands_.front());
    commands_.pop_front();
    return command;
}

CameraTetherSession::Command CameraTetherSession::heldDecision() {
    std::unique_lock<std::mutex> lock(mutex_);
    wake_.wait(lock, [this] { return abandonHeld_ || !commands_.empty(); });
    if (abandonHeld_) return {};
    Command command = std::move(commands_.front());
    commands_.pop_front();
    return command;
}

void CameraTetherSession::tick() {
    pollCapture();
    if (status_.phase == CameraPhase::Importing) importNextFromCard();
    if (status_.phase == CameraPhase::Ready && status_.liveView) previewIfDue();
    if (status_.phase == CameraPhase::Ready) fetchWantedPreview();
}

void CameraTetherSession::enter(CameraPhase next, const CameraError& error) {
    if (!canEnter(status_.phase, next)) return;
    status_.phase = next;
    status_.error = error;
    if (!isConnected(next)) {
        status_.liveView = false;
        if (next != CameraPhase::Lost) status_.camera = {};
    }
    publish();
}

void CameraTetherSession::publish() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        published_ = status_;
        if (!status_.liveView) mailbox_.reset();
        if (!isConnected(status_.phase)) {
            wantedThumbnails_.clear();
            wantedPreview_.reset();
        }
    }
    emit statusChanged();
}

void CameraTetherSession::reject(CameraErrorCode code, const char* reason) {
    emit operationFailed({code, QString::fromLatin1(reason), {}});
}

// 断线时把进行中的操作各自收尾，再进入 Lost。返回 true 表示连接已经没了。
bool CameraTetherSession::leaveIfLost(const CameraError& error) {
    if (error.code != CameraErrorCode::ConnectionLost && error.code != CameraErrorCode::NoCamera) return false;
    if (status_.phase == CameraPhase::Importing) finishImport(error);
    if (status_.phase == CameraPhase::Capturing) finishShutter(error);
    transport_->close();
    enter(CameraPhase::Lost, error);
    return true;
}

// 每次连接前都做一遍：上次可能因为磁盘没挂载或清单读不了而没做完，没有残留时只是查一下清单。
void CameraTetherSession::recover() {
    CameraRecoveryReport report;
    if (const CameraError error = store_->recover(&report)) emit operationFailed(error);
    if (!report.isEmpty()) emit recoveryFinished(report);
}

void CameraTetherSession::scan() {
    if (!canEnter(status_.phase, CameraPhase::Scanning)) return reject(CameraErrorCode::WrongState, "scan");
    enter(CameraPhase::Scanning);
    std::vector<CameraPort> ports;
    const CameraError error = transport_->enumerate(&ports);
    enter(CameraPhase::Idle, error);
    if (error) emit operationFailed(error);
    else emit camerasFound(QVector<CameraPort>(ports.begin(), ports.end()));
}

void CameraTetherSession::connectTo(const CameraPort& port, CaptureTarget target, std::shared_ptr<const std::atomic<bool>> abort) {
    if (!canEnter(status_.phase, CameraPhase::Connecting)) return reject(CameraErrorCode::WrongState, "connect");
    recover();
    status_.port = port;
    enter(CameraPhase::Connecting);
    CameraInfo info;
    CameraError error = abort->load(std::memory_order_acquire)
        ? CameraError{CameraErrorCode::Cancelled, {}, {}}
        : transport_->open(port, target, &info, abort);
    // 不能中断的驱动可能在取消之后仍返回成功：立刻关掉，不再进入 Ready。
    if (!error && abort->load(std::memory_order_acquire)) {
        transport_->close();
        error = {CameraErrorCode::Cancelled, {}, {}};
    }
    if (error) {
        // 刚接通就被挂断，对用户来说是没连上，不是用到一半断线。
        if (error.code == CameraErrorCode::ConnectionLost) error.code = CameraErrorCode::NoCamera;
        enter(CameraPhase::Idle, error);
        emit operationFailed(error);
        return;
    }
    abandon_ = std::move(abort);
    status_.camera = info;
    eventFailures_ = 0;
    enter(CameraPhase::Ready);
}

// 断开前收完在途的照片：按过快门还没到的那张，以及 RAW+JPEG 里还没到的另一张。
// 相机内存里的照片断开就没了，有多少收多少；卡里的断开后还在，只收在途的这一次。
// 相机一直连拍时每张都会推迟 settled，所以总时间另有上限。
void CameraTetherSession::drainCaptures() {
    const auto start = Clock::now();
    const auto limit = start + timing_.lastShotGrace + timing_.partnerWait;
    auto settled = status_.phase == CameraPhase::Capturing ? std::min(start + timing_.lastShotGrace, shutterDeadline_)
                                                           : lastCaptureAt_ + timing_.partnerWait;
    const bool shotInFlight = settled > start;
    bool fromMemory = false;
    while (isConnected(status_.phase) && status_.phase != CameraPhase::HoldingCapture) {
        const auto now = Clock::now();
        if (now >= limit) {
            if (fromMemory) finishShutter({CameraErrorCode::ShotMayBeLost, {}, {}});
            return;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(std::min(settled, limit) - now);
        const auto wait = std::clamp(remaining, std::chrono::milliseconds(0), timing_.eventPoll);
        std::optional<CapturedPhoto> photo;
        const CameraError error = transport_->nextCapture(static_cast<int>(wait.count()), &photo);
        if (photo) {
            if (std::holds_alternative<CardPhoto>(*photo) && !shotInFlight) continue;
            fromMemory = std::holds_alternative<MemoryCapture>(*photo);
            ingest(*photo);
            settled = lastCaptureAt_ + timing_.partnerWait;
            continue;
        }
        if (lostWhilePolling(error) || Clock::now() >= settled) return;
    }
}

void CameraTetherSession::disconnectNow() {
    drainCaptures();
    if (status_.phase == CameraPhase::HoldingCapture) {
        abandon_ = currentAbort();  // 连接还要继续用，不能留着已经置位的标志
        return reject(CameraErrorCode::CapturePending, "disconnect");
    }
    closeCamera();
    enter(CameraPhase::Idle);
}

void CameraTetherSession::closeCamera() {
    if (status_.phase == CameraPhase::Importing) finishImport({CameraErrorCode::Cancelled, {}, {}});
    if (status_.phase == CameraPhase::Capturing) finishShutter({CameraErrorCode::ShotMayBeLost, {}, {}});
    if (status_.liveView) transport_->stopPreview();
    transport_->close();
}

// 清掉上一次留下的取消标记后才公开新状态，界面看到 Importing 时按下的取消一定有效。
void CameraTetherSession::beginCardOperation(CameraPhase phase) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cancelCard_.store(stopping_.load(std::memory_order_acquire), std::memory_order_release);
    }
    enter(phase);
}

void CameraTetherSession::list() {
    if (status_.phase != CameraPhase::Ready) return reject(CameraErrorCode::WrongState, "list card");
    beginCardOperation(CameraPhase::Listing);
    std::vector<CardPhoto> photos;
    const CameraError error = transport_->listCard(&photos, cancelCard_);
    if (error) emit operationFailed(error);
    if (leaveIfLost(error)) return;
    if (!error) store_->markImported(status_.camera.sourceId(), &photos);
    enter(CameraPhase::Ready, error);
    if (!error) emit cardListed(QVector<CardPhoto>(photos.begin(), photos.end()));
}

void CameraTetherSession::startImport(std::vector<CardPhoto> photos) {
    if (status_.phase != CameraPhase::Ready) return reject(CameraErrorCode::WrongState, "import");
    importQueue_ = std::move(photos);
    importNext_ = 0;
    importSummary_ = {};
    status_.importDone = 0;
    status_.importTotal = static_cast<int>(importQueue_.size());
    beginCardOperation(CameraPhase::Importing);
}

void CameraTetherSession::fireShutter(Clock::time_point pressedAt) {
    if (status_.phase == CameraPhase::HoldingCapture) return reject(CameraErrorCode::CapturePending, "shutter");
    if (status_.phase != CameraPhase::Ready) {
        return reject(isConnected(status_.phase) ? CameraErrorCode::CameraBusy : CameraErrorCode::WrongState, "shutter");
    }
    // 相机忙了很久之后才轮到的快门已经不是用户想要的那一刻。
    if (Clock::now() - pressedAt > timing_.staleShutter) return reject(CameraErrorCode::CameraBusy, "stale shutter");
    enter(CameraPhase::Capturing);
    const CameraError error = transport_->pressShutter();
    // 没有触发接口的相机要等拍完才返回，限时从这里算起。
    shutterDeadline_ = Clock::now() + timing_.shutterTimeout;
    if (!error || leaveIfLost(error)) return;
    finishShutter(error);
}

void CameraTetherSession::switchLiveView(bool enabled) {
    if (!isConnected(status_.phase)) {
        if (enabled) reject(CameraErrorCode::WrongState, "live view");
        return;
    }
    if (enabled == status_.liveView) return;
    if (enabled && !status_.camera.canPreview) return reject(CameraErrorCode::NotSupported, "live view");
    if (!enabled) transport_->stopPreview();
    status_.liveView = enabled;
    previewFailures_ = 0;
    nextFrameAt_ = Clock::now();
    publish();
}

void CameraTetherSession::pollCapture() {
    const auto now = Clock::now();
    auto wait = timing_.eventPoll;
    if (status_.phase == CameraPhase::Importing || (status_.phase == CameraPhase::Ready && previewsWanted())) {
        wait = std::chrono::milliseconds(0);
    } else if (status_.liveView && status_.phase == CameraPhase::Ready) {
        const auto untilFrame = std::chrono::duration_cast<std::chrono::milliseconds>(nextFrameAt_ - now);
        wait = std::clamp(untilFrame, std::chrono::milliseconds(0), timing_.eventPoll);
    }
    std::optional<CapturedPhoto> photo;
    const CameraError error = transport_->nextCapture(static_cast<int>(wait.count()), &photo);
    if (photo) ingest(*photo);
    if (lostWhilePolling(error)) return;
    if (status_.phase == CameraPhase::Capturing && Clock::now() >= shutterDeadline_) {
        finishShutter({CameraErrorCode::ShutterTimeout, {}, {}});
    }
}

// 个别事件读取失败很常见；持续失败才说明连接坏了，间隔一下避免空转。返回 true 表示连接已经没了。
bool CameraTetherSession::lostWhilePolling(const CameraError& error) {
    if (!error) {
        eventFailures_ = 0;
        return false;
    }
    const bool dead = error.code != CameraErrorCode::CameraBusy && ++eventFailures_ >= kMaxConsecutiveFailures;
    if (leaveIfLost(dead ? CameraError{CameraErrorCode::ConnectionLost, error.detail, {}} : error)) return true;
    std::this_thread::sleep_for(kFailureBackoff);
    return false;
}

void CameraTetherSession::ingest(const CapturedPhoto& photo) {
    if (const auto* card = std::get_if<CardPhoto>(&photo)) saveCardCapture(*card);
    else saveMemoryCapture(std::get<MemoryCapture>(photo));
    lastCaptureAt_ = Clock::now();
}

void CameraTetherSession::saveCardCapture(const CardPhoto& photo) {
    ImportedOriginal original;
    const CameraError error = importCardPhoto(photo, &original, kNeverAbort);
    if (error) emit photoFailed(photo.name, error);
    else emit photoImported(original);
    if (!leaveIfLost(error) && status_.phase == CameraPhase::Capturing) finishShutter(error);
}

void CameraTetherSession::saveMemoryCapture(const MemoryCapture& photo) {
    // 先整张收进 RAM 再写盘：相机里已经没有它了，写盘失败时手里必须还有完整的一份。
    // 这一步不响应取消和退出，否则等于主动丢掉照片。
    HeldCapture held{photo, {}};
    const CameraError error = transport_->download(photo, [&held](const char* data, size_t size) {
        held.bytes.append(data, static_cast<qsizetype>(size));
    }, [](quint64) {}, kNeverAbort);
    if (error || held.bytes.isEmpty()) {
        const CameraError failure = error ? error
            : CameraError{CameraErrorCode::TransferIncomplete, QStringLiteral("camera returned no data"), {}};
        emit photoFailed(held.photo.name, failure);
        if (!leaveIfLost(failure) && status_.phase == CameraPhase::Capturing) finishShutter(failure);
        return;
    }
    held.photo.name = captureName(held.photo.name, held.bytes);
    held.photo.size = static_cast<quint64>(held.bytes.size());
    held.photo.sha256 = QString::fromLatin1(QCryptographicHash::hash(held.bytes, QCryptographicHash::Sha256).toHex());
    held_ = std::move(held);
    if (storeHeld() && status_.phase == CameraPhase::Capturing) finishShutter({});
}

// 把 held_ 写入磁盘。成功后清空；失败则停在 HoldingCapture，照片留在 RAM。
bool CameraTetherSession::storeHeld() {
    CameraError error;
    ImportedOriginal original;
    if (auto transfer = store_->begin(status_.camera.sourceId(), held_->photo, &error)) {
        transfer->write(held_->bytes.constData(), static_cast<size_t>(held_->bytes.size()));
        error = transfer->commit(&original);
    }
    if (!error) {
        held_.reset();
        emit photoImported(original);
        return true;
    }
    emit captureHeld(held_->photo.name, error);
    if (status_.phase == CameraPhase::Importing) finishImport(error);
    if (status_.phase == CameraPhase::Capturing) finishShutter({CameraErrorCode::CapturePending, {}, {}});
    if (status_.phase == CameraPhase::HoldingCapture) {
        status_.error = error;
        publish();
    } else {
        enter(CameraPhase::HoldingCapture, error);
    }
    return false;
}

CameraError CameraTetherSession::importCardPhoto(
    const CardPhoto& photo, ImportedOriginal* original, const std::atomic<bool>& abort) {
    const QString sourceId = status_.camera.sourceId();
    const auto readCard = [this, &photo](quint64 offset, char* buffer, size_t size) {
        return !transport_->readCard(photo, offset, buffer, size);
    };
    if (const auto known = store_->findImported(sourceId, photo, readCard)) {
        *original = *known;
        return {};
    }
    CameraError error;
    const auto transfer = store_->begin(sourceId, photo, &error);
    if (!transfer) return error;
    quint64 received = 0;
    const auto write = [&](const char* data, size_t size) {
        transfer->write(data, size);
        reportImportProgress(received += size);
    };
    error = transport_->download(photo, write, [this](quint64 bytes) { reportImportProgress(bytes); }, abort);
    return error ? error : transfer->commit(original);
}

void CameraTetherSession::importNextFromCard() {
    if (cancelCard_.load(std::memory_order_acquire)) return finishImport({CameraErrorCode::Cancelled, {}, {}});
    if (importNext_ == importQueue_.size()) return finishImport({});
    const CardPhoto photo = importQueue_[importNext_];
    status_.importName = photo.name;
    status_.importSize = photo.size;
    status_.importBytes = 0;
    ImportedOriginal original;
    const CameraError error = importCardPhoto(photo, &original, transport_->canAbandonDownload() ? cancelCard_ : stopping_);
    if (error.code == CameraErrorCode::Cancelled) return finishImport(error);
    ++importNext_;
    emit cardPhotoFinished(photo, error);
    if (error) {
        ++importSummary_.failed;
        emit photoFailed(photo.name, error);
        if (leaveIfLost(error)) return;
        // 磁盘写不进去时后面的也一样会失败，停下来让用户处理。
        if (error.code == CameraErrorCode::StorageFull || error.code == CameraErrorCode::StorageUnavailable) {
            return finishImport(error);
        }
    } else {
        ++(original.reused ? importSummary_.reused : importSummary_.imported);
        emit photoImported(original);
    }
    status_.importDone = static_cast<int>(importNext_);
    publish();
}

void CameraTetherSession::finishImport(const CameraError& stoppedBy) {
    importSummary_.notStarted = static_cast<int>(importQueue_.size() - importNext_);
    importSummary_.stoppedBy = stoppedBy;
    importQueue_.clear();
    importNext_ = 0;
    status_.importName.clear();
    status_.importBytes = status_.importSize = 0;
    enter(CameraPhase::Ready, stoppedBy);
    emit importFinished(importSummary_);
}

void CameraTetherSession::finishShutter(const CameraError& error) {
    enter(CameraPhase::Ready, error);
    emit shutterFinished(error);
}

void CameraTetherSession::previewIfDue() {
    const auto now = Clock::now();
    if (now < nextFrameAt_) return;
    nextFrameAt_ = now + timing_.previewInterval;
    QByteArray jpeg;
    CameraError error = transport_->previewFrame(&jpeg);
    QImage image;
    // 在这里解码，UI 线程只负责显示。
    if (!error && !image.loadFromData(jpeg, "JPEG")) error = {CameraErrorCode::CameraFault, QStringLiteral("undecodable frame"), {}};
    if (error) {
        if (leaveIfLost(error)) return;
        // 刚开取景或对焦时会缺几帧，持续取不到才关闭。
        if (error.code != CameraErrorCode::NotSupported && ++previewFailures_ < kMaxConsecutiveFailures) return;
        transport_->stopPreview();
        status_.liveView = false;
        status_.error = error;
        publish();
        emit liveViewStopped(error);
        return;
    }
    previewFailures_ = 0;
    bool wasEmpty = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        wasEmpty = !mailbox_.has_value();
        mailbox_ = CameraLiveViewFrame{std::move(image), ++frameSequence_};
    }
    if (wasEmpty) emit liveViewFrameReady();
}

}  // namespace rawlab
