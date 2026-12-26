#pragma once

#include "Bridge/ObjectMask/ObjectMaskCore.h"
#include "sony2fuji_raster_mask.h"

#include <QColor>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QSemaphore>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace object_test {

// 照片 240x160，亮的一块在 x 30..90, y 20..60（与 Mac ObjectMaskChecks.swift 一致）。
inline QString createBrightPhoto(const QString& path, const QSize& size = {240, 160}) {
    QImage image(size, QImage::Format_RGB888);
    image.fill(QColor(64, 64, 64));
    const int x0 = size.width() * 30 / 240;
    const int x1 = size.width() * 90 / 240;
    const int y0 = size.height() * 20 / 160;
    const int y1 = size.height() * 60 / 160;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) image.setPixelColor(x, y, QColor(220, 220, 220));
    }
    return image.save(path) ? path : QString();
}

inline std::shared_ptr<const rawlab::RasterMaskParams> encodeRaster(
    const std::vector<uint8_t>& pixels,
    int width,
    int height,
    const QString& source = QStringLiteral("fake/object/1"),
    std::array<float, 4> rect = {0.0f, 0.0f, 1.0f, 1.0f}
) {
    char* data = nullptr;
    const int32_t st = sony2fuji_raster_mask_encode(
        pixels.data(), static_cast<uint32_t>(width), static_cast<uint32_t>(height), static_cast<size_t>(width), &data);
    const QString b64 = st == 0 && data != nullptr ? QString::fromLatin1(data) : QString();
    sony2fuji_raster_mask_free(data);
    return rawlab::RasterMaskParams::fromJson(QJsonObject{
        {QStringLiteral("width"), width},
        {QStringLiteral("height"), height},
        {QStringLiteral("encoding"), QStringLiteral("zlib-r8")},
        {QStringLiteral("data"), b64},
        {QStringLiteral("source"), source},
        {QStringLiteral("rect"), QJsonArray{rect[0], rect[1], rect[2], rect[3]}}
    });
}

inline rawlab::ObjectSelection makeBrightSelection(int width, int height, const std::vector<uint8_t>& pixels, bool fine) {
    rawlab::ObjectSelection sel;
    sel.raster = encodeRaster(pixels, width, height, fine ? QStringLiteral("fake/object/1;edge=birefnet-1024")
                                                          : QStringLiteral("fake/object/1;edge=none"));
    sel.coverage = QByteArray(reinterpret_cast<const char*>(pixels.data()), static_cast<qsizetype>(pixels.size()));
    sel.hasFineEdge = fine;
    return sel;
}

// 亮块替身核心：可在指定步骤（open/select/refine）卡住门栓，记录全部调用和提示。
class BrightObjectCore final : public rawlab::ObjectMaskCore {
public:
    std::atomic<bool> fineEdge{true};
    std::function<rawlab::ObjectMaskReady(const std::string&)> onCheckReady;
    std::function<std::optional<rawlab::ObjectMaskFailure>(const std::string&)> failureOverride;

    std::shared_ptr<QSemaphore> hold(const std::string& stage) {
        auto sem = std::make_shared<QSemaphore>(0);
        const std::lock_guard<std::mutex> lock(mutex_);
        gates_[stage] = sem;
        return sem;
    }

    std::vector<std::string> calls() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }

    std::vector<rawlab::ObjectPrompt> prompts() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return prompts_;
    }

    std::string lastDeviceId() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return lastDeviceId_;
    }

    rawlab::ObjectMaskReady checkReady(const std::string& deviceId) override {
        note("checkReady");
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            lastDeviceId_ = deviceId;
        }
        if (onCheckReady) return onCheckReady(deviceId);
        if (failureOverride) {
            if (auto f = failureOverride("checkReady")) return {f, {}, false};
        }
        return {std::nullopt, QStringLiteral("/fake-object-model"), false};
    }

    rawlab::ObjectMaskAnswer open(
        const QImage& picture,
        const QString& /*modelDirectory*/,
        const std::string& deviceId,
        const rawlab::SubjectMaskCancel& cancel
    ) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            lastDeviceId_ = deviceId;
        }
        note("open", cancel);
        if (cancel && cancel->load(std::memory_order_acquire)) return {rawlab::ObjectMaskFailure::Cancelled, std::nullopt, {}};
        if (failureOverride) {
            if (auto f = failureOverride("open")) return {f, std::nullopt, {}};
        }
        if (picture.isNull()) return {rawlab::ObjectMaskFailure::Failed, std::nullopt, QStringLiteral("null picture")};
        const QImage gray = picture.convertToFormat(QImage::Format_Grayscale8);
        std::vector<uint8_t> bright(static_cast<size_t>(gray.width()) * static_cast<size_t>(gray.height()), 0u);
        for (int y = 0; y < gray.height(); ++y) {
            const uchar* row = gray.constScanLine(y);
            for (int x = 0; x < gray.width(); ++x) {
                bright[static_cast<size_t>(y) * static_cast<size_t>(gray.width()) + static_cast<size_t>(x)] =
                    row[x] > 110u ? 255u : 0u;
            }
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        brightW_ = gray.width();
        brightH_ = gray.height();
        bright_ = std::move(bright);
        return {};
    }

    rawlab::ObjectMaskAnswer select(const rawlab::ObjectPrompt& prompt, const rawlab::SubjectMaskCancel& cancel) override {
        return runAsk("select", prompt, cancel, false);
    }

    rawlab::ObjectMaskAnswer refine(
        const rawlab::ObjectPrompt& prompt,
        const rawlab::ObjectRasterBudget& /*freeBudget*/,
        const std::array<std::string, rawlab::kSubjectMaskLevelCount>& /*fineModelDirectories*/,
        const rawlab::SubjectMaskCancel& cancel
    ) override {
        return runAsk("refine", prompt, cancel, fineEdge.load());
    }

    void idle() override { note("idle"); }
    void close() override { note("close"); }

private:
    void note(const std::string& name, const rawlab::SubjectMaskCancel& cancel = {}) {
        std::shared_ptr<QSemaphore> gate;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            calls_.push_back(name);
            const auto it = gates_.find(name);
            if (it != gates_.end()) {
                gate = it->second;
                gates_.erase(it);
            }
        }
        if (gate) {
            while (!gate->tryAcquire(1, 5)) {
                if (cancel && cancel->load(std::memory_order_acquire)) break;
            }
        }
    }

    rawlab::ObjectMaskAnswer runAsk(
        const std::string& name,
        const rawlab::ObjectPrompt& prompt,
        const rawlab::SubjectMaskCancel& cancel,
        bool fine
    ) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            prompts_.push_back(prompt);
        }
        note(name, cancel);
        if (cancel && cancel->load(std::memory_order_acquire)) return {rawlab::ObjectMaskFailure::Cancelled, std::nullopt, {}};
        if (failureOverride) {
            if (auto f = failureOverride(name)) return {f, std::nullopt, {}};
        }
        int w = 0;
        int h = 0;
        std::vector<uint8_t> pixels;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            w = brightW_;
            h = brightH_;
            pixels = bright_;
        }
        if (w <= 0 || h <= 0 || pixels.empty()) return {rawlab::ObjectMaskFailure::Failed, std::nullopt, {}};
        const auto isBright = [&](double x, double y) {
            const int px = std::clamp(static_cast<int>(x * w), 0, w - 1);
            const int py = std::clamp(static_cast<int>(y * h), 0, h - 1);
            return pixels[static_cast<size_t>(py) * static_cast<size_t>(w) + static_cast<size_t>(px)] != 0u;
        };
        bool hit = false;
        if (prompt.box) {
            hit = isBright(prompt.box->center().x(), prompt.box->center().y());
        } else if (!prompt.points.empty()) {
            hit = isBright(prompt.points.front().x, prompt.points.front().y);
        }
        if (!hit) return {};
        return {std::nullopt, makeBrightSelection(w, h, pixels, fine), {}};
    }

    mutable std::mutex mutex_;
    std::vector<std::string> calls_;
    std::vector<rawlab::ObjectPrompt> prompts_;
    std::map<std::string, std::shared_ptr<QSemaphore>> gates_;
    std::string lastDeviceId_;
    int brightW_ = 0;
    int brightH_ = 0;
    std::vector<uint8_t> bright_;
};

}  // namespace object_test
