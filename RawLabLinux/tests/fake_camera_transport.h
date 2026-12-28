#pragma once

#include "Tether/CameraTransport.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

// 测试线程摆布的假相机。FakeCameraTransport 是会话看到的那一面，在会话线程上访问它。
class FakeCamera {
public:
    using Error = rawlab::CameraError;
    using Code = rawlab::CameraErrorCode;

    void putOnCard(const QString& name, const QByteArray& bytes, qint64 modified = 1700000000) {
        std::lock_guard<std::mutex> lock(mutex);
        card[name] = {bytes, modified};
    }
    // 机身快门：照片进卡或只在相机内存里，下一次取事件时出现。
    void shootToCard(const QString& name, const QByteArray& bytes) {
        std::lock_guard<std::mutex> lock(mutex);
        addCardShot(name, bytes);
    }
    void shootToMemory(const QString& name, const QByteArray& bytes) {
        std::lock_guard<std::mutex> lock(mutex);
        addMemoryShot(name, bytes);
    }
    // 快门按下 delay 之后照片才出现，模拟曝光、机内处理和传输。
    void addLater(std::chrono::milliseconds delay, std::function<void(FakeCamera&)> shot) {
        later.emplace_back(std::chrono::steady_clock::now() + delay, std::move(shot));
    }
    void set(const std::function<void(FakeCamera&)>& change) {
        std::lock_guard<std::mutex> lock(mutex);
        change(*this);
        changed.notify_all();
    }
    template <typename T>
    T get(T FakeCamera::* member) {
        std::lock_guard<std::mutex> lock(mutex);
        return this->*member;
    }

    void addCardShot(const QString& name, const QByteArray& bytes) {
        card[name] = {bytes, 1700000000};
        shots.push_back(rawlab::CardPhoto{kFolder, name, static_cast<quint64>(bytes.size()), 1700000000});
    }
    void addMemoryShot(const QString& name, const QByteArray& bytes) {
        memory.push_back({name, bytes});
        shots.push_back(rawlab::MemoryCapture{QStringLiteral("/"), name, static_cast<quint64>(bytes.size()), {}});
    }

    struct CardFile { QByteArray bytes; qint64 modified = 0; };
    inline static const QString kFolder = QStringLiteral("/store_00010001/DCIM/100MSDCF");

    std::mutex mutex;
    std::condition_variable changed;
    std::map<QString, CardFile> card;
    std::deque<std::pair<QString, QByteArray>> memory;
    std::deque<rawlab::CapturedPhoto> shots;
    std::deque<std::pair<std::chrono::steady_clock::time_point, std::function<void(FakeCamera&)>>> later;
    std::function<void(FakeCamera&)> onShutter;
    std::chrono::milliseconds shutterBlocks{0};  // pressShutter 自己占用这么久
    Error enumerateError, openError, listError;
    QString model = QStringLiteral("ILCE-7M4");
    bool holdEnumerate = false;
    bool plugged = true;
    QString usbPort = QStringLiteral("usb:001,007");  // 每次重新插上都会变
    QString twinPort;                  // 不为空时还插着另一台同型号的相机
    int opens = 0, closes = 0;
    bool holdOpen = false;             // 置位时连接一直停着，直到清除或取消
    bool ignoreOpenAbort = false;      // 模拟不可中断的驱动：忽略 abort，放行后照常返回成功
    bool opening = false;              // 有一次连接正停在 open() 中
    bool holdPreviews = false;         // 同上，用于缩略图
    bool abandonsDownloads = false;    // 像 Wi-Fi 连接那样可以放弃当前这张
    std::map<QString, QByteArray> thumbnails;
    std::vector<std::pair<QString, bool>> previewed;
    bool hold = false;                 // 置位时，列卡和下载停在半路，直到清除或拔线
    qint64 unplugAfterBytes = -1;      // 下载到这么多字节时拔线
    bool halfway = false;              // 有一次列卡或下载正停在半路
    QByteArray previewJpeg;
    int previewFrames = 0, previewStops = 0, shutters = 0, downloads = 0;
    rawlab::CaptureTarget target = rawlab::CaptureTarget::MemoryCard;
    QString serial = QStringLiteral("0001");
    std::thread::id thread;
    bool oneThread = true, destroyed = false;
};

class FakeCameraTransport final : public rawlab::CameraTransport {
public:
    explicit FakeCameraTransport(std::shared_ptr<FakeCamera> camera) : camera_(std::move(camera)) {}
    ~FakeCameraTransport() override {
        const Access access(*this);
        camera_->destroyed = true;
    }

    rawlab::CameraError enumerate(std::vector<rawlab::CameraPort>* ports) override {
        Access access(*this);
        while (camera_->holdEnumerate) camera_->changed.wait_for(access.lock, std::chrono::milliseconds(5));
        if (camera_->plugged) ports->push_back({QStringLiteral("Sony ") + camera_->model, camera_->usbPort});
        if (!camera_->twinPort.isEmpty()) ports->push_back({QStringLiteral("Sony ") + camera_->model, camera_->twinPort});
        return camera_->enumerateError;
    }
    rawlab::CameraError open(const rawlab::CameraPort& port, rawlab::CaptureTarget target, rawlab::CameraInfo* info,
                             std::shared_ptr<const std::atomic<bool>> abort) override {
        Access access(*this);
        camera_->opening = camera_->holdOpen;
        while (camera_->holdOpen && (camera_->ignoreOpenAbort || !*abort)) {
            camera_->changed.wait_for(access.lock, std::chrono::milliseconds(5));
        }
        camera_->opening = false;
        if (!camera_->ignoreOpenAbort && *abort) return {FakeCamera::Code::Cancelled, {}, {}};
        ++camera_->opens;
        if (!camera_->plugged) return gone();
        if (port.path.startsWith(QStringLiteral("usb:")) && port.path != camera_->usbPort) return {FakeCamera::Code::NoCamera, port.path, {}};
        if (camera_->openError) return camera_->openError;
        camera_->target = target;
        *info = {QStringLiteral("Sony"), camera_->model, camera_->serial, true, !camera_->previewJpeg.isEmpty()};
        return {};
    }
    void close() override {
        const Access access(*this);
        ++camera_->closes;
    }

    rawlab::CameraError listCard(std::vector<rawlab::CardPhoto>* photos, const std::atomic<bool>& cancel) override {
        Access access(*this);
        waitHalfway(access, cancel);
        if (cancel) return {FakeCamera::Code::Cancelled, {}, {}};
        if (!camera_->plugged) return gone();
        if (camera_->listError) return camera_->listError;
        for (const auto& [name, file] : camera_->card) {
            photos->push_back({FakeCamera::kFolder, name, static_cast<quint64>(file.bytes.size()), file.modified});
        }
        return {};
    }
    rawlab::CameraError readCard(const rawlab::CardPhoto& photo, quint64 offset, char* buffer, size_t size) override {
        const Access access(*this);
        const auto file = camera_->card.find(photo.name);
        if (!camera_->plugged || file == camera_->card.end()) return gone();
        std::memcpy(buffer, file->second.bytes.constData() + offset, size);
        return {};
    }
    rawlab::CameraError download(const rawlab::CapturedPhoto& photo, const ByteSink& sink, const Progress&,
                                 const std::atomic<bool>& abort) override {
        Access access(*this);
        ++camera_->downloads;
        QByteArray bytes;
        if (const auto* card = std::get_if<rawlab::CardPhoto>(&photo)) {
            const auto file = camera_->card.find(card->name);
            if (file == camera_->card.end()) return {FakeCamera::Code::CameraFault, QStringLiteral("no such file"), {}};
            bytes = file->second.bytes;
        } else {
            // 取走即从相机内存消失。
            if (camera_->memory.empty()) return {FakeCamera::Code::CameraFault, QStringLiteral("already taken"), {}};
            bytes = camera_->memory.front().second;
            camera_->memory.pop_front();
        }
        const qsizetype half = bytes.size() / 2;
        sink(bytes.constData(), static_cast<size_t>(half));
        if (camera_->unplugAfterBytes >= 0 && camera_->unplugAfterBytes <= half) camera_->plugged = false;
        waitHalfway(access, abort);
        if (abort) return {FakeCamera::Code::Cancelled, {}, {}};
        if (!camera_->plugged) return gone();
        sink(bytes.constData() + half, static_cast<size_t>(bytes.size() - half));
        return {};
    }

    bool canAbandonDownload() const override { return camera_->abandonsDownloads; }
    rawlab::CameraError cardPreview(const rawlab::CardPhoto& photo, bool large, QByteArray* jpeg, const std::atomic<bool>& abort) override {
        Access access(*this);
        camera_->previewed.push_back({photo.name, large});
        while (camera_->holdPreviews && !abort) camera_->changed.wait_for(access.lock, std::chrono::milliseconds(5));
        if (abort) return {FakeCamera::Code::Cancelled, {}, {}};
        if (!camera_->plugged) return gone();
        const auto found = camera_->thumbnails.find(photo.name);
        if (found == camera_->thumbnails.end()) return {FakeCamera::Code::NotSupported, {}, {}};
        *jpeg = found->second;
        return {};
    }

    rawlab::CameraError pressShutter() override {
        const Access access(*this);
        if (!camera_->plugged) return gone();
        ++camera_->shutters;
        std::this_thread::sleep_for(camera_->shutterBlocks);
        if (camera_->onShutter) camera_->onShutter(*camera_);
        return {};
    }
    rawlab::CameraError nextCapture(int timeoutMs, std::optional<rawlab::CapturedPhoto>* photo) override {
        Access access(*this);
        photo->reset();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        for (;;) {
            const auto now = std::chrono::steady_clock::now();
            while (!camera_->later.empty() && camera_->later.front().first <= now) {
                const auto shot = std::move(camera_->later.front().second);
                camera_->later.pop_front();
                shot(*camera_);
            }
            if (!camera_->shots.empty() || !camera_->plugged || now >= deadline) break;
            camera_->changed.wait_until(access.lock, std::min(deadline, now + std::chrono::milliseconds(5)));
        }
        if (!camera_->shots.empty()) {
            *photo = camera_->shots.front();
            camera_->shots.pop_front();
            return {};
        }
        return camera_->plugged ? rawlab::CameraError{} : gone();
    }
    rawlab::CameraError previewFrame(QByteArray* jpeg) override {
        const Access access(*this);
        if (!camera_->plugged) return gone();
        ++camera_->previewFrames;
        *jpeg = camera_->previewJpeg;
        return {};
    }
    void stopPreview() override {
        const Access access(*this);
        ++camera_->previewStops;
    }

private:
    struct Access {
        explicit Access(FakeCameraTransport& self) : lock(self.camera_->mutex) {
            FakeCamera& camera = *self.camera_;
            if (camera.thread == std::thread::id()) camera.thread = std::this_thread::get_id();
            camera.oneThread = camera.oneThread && camera.thread == std::this_thread::get_id();
        }
        std::unique_lock<std::mutex> lock;
    };

    static rawlab::CameraError gone() { return {FakeCamera::Code::ConnectionLost, QStringLiteral("unplugged"), {}}; }

    void waitHalfway(Access& access, const std::atomic<bool>& stop) {
        camera_->halfway = camera_->hold;
        while (camera_->hold && camera_->plugged && !stop) camera_->changed.wait_for(access.lock, std::chrono::milliseconds(5));
        camera_->halfway = false;
    }

    std::shared_ptr<FakeCamera> camera_;
};
