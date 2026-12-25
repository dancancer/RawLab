#pragma once

#include "Bridge/DevelopController.h"
#include "Bridge/SubjectMask/SubjectMaskController.h"
#include "Viewport/LocalToolsOverlayItem.h"
#include "sony2fuji_raster_mask.h"

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTest>

#include <functional>
#include <mutex>
#include <vector>

namespace subject_test {

// 灰底照片，中间一个亮一点的方块当主体。
inline QString createPhoto(const QString& path, const QSize& size = {480, 320}) {
    QImage image(size, QImage::Format_RGB888);
    image.fill(QColor(96, 96, 96));
    for (int y = size.height() / 4; y < size.height() * 3 / 4; ++y) {
        for (int x = size.width() / 4; x < size.width() * 3 / 4; ++x) image.setPixelColor(x, y, QColor(170, 140, 110));
    }
    return image.save(path) ? path : QString();
}

// 选中中间那个方块的蒙版。
inline std::shared_ptr<const rawlab::RasterMaskParams> subjectMask(int width = 96, int height = 64) {
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height));
    for (int y = height / 4; y < height * 3 / 4; ++y) {
        for (int x = width / 4; x < width * 3 / 4; ++x) pixels[static_cast<size_t>(y * width + x)] = 255u;
    }
    char* data = nullptr;
    const int32_t status = sony2fuji_raster_mask_encode(
        pixels.data(), static_cast<uint32_t>(width), static_cast<uint32_t>(height), static_cast<size_t>(width), &data);
    const QString text = status == 0 ? QString::fromLatin1(data) : QString();
    sony2fuji_raster_mask_free(data);
    return rawlab::RasterMaskParams::fromJson(QJsonObject{
        {QStringLiteral("width"), width}, {QStringLiteral("height"), height}, {QStringLiteral("encoding"), QStringLiteral("zlib-r8")},
        {QStringLiteral("data"), text}, {QStringLiteral("source"), QStringLiteral("birefnet-lite-1024/subject/1")}});
}

inline rawlab::SubjectMaskDetection detection(
    rawlab::SubjectMaskOutcome outcome, rawlab::SubjectMaskLevel level = rawlab::SubjectMaskLevel::Fine) {
    rawlab::SubjectMaskDetection out;
    out.outcome = outcome;
    out.level = level;
    if (outcome == rawlab::SubjectMaskOutcome::Ok) out.raster = subjectMask();
    return out;
}

// 不需要显卡和模型的核心替身；held 时停住，直到测试放行或用户取消。
class FakeSubjectCore final : public rawlab::SubjectMaskCore {
public:
    std::function<rawlab::SubjectMaskDetection(const rawlab::SubjectMaskRequest&)> onDetect =
        [](const rawlab::SubjectMaskRequest&) { return detection(rawlab::SubjectMaskOutcome::Ok); };
    std::atomic<bool> held{false};
    QSemaphore proceed;

    rawlab::SubjectMaskDetection detect(const rawlab::SubjectMaskRequest& request) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            requests_.push_back(request);
        }
        while (held && !proceed.tryAcquire(1, 5)) {
            if (request.isCancelled()) return detection(rawlab::SubjectMaskOutcome::Cancelled);
        }
        return onDetect(request);
    }
    std::vector<rawlab::SubjectMaskRequest> requests() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return requests_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<rawlab::SubjectMaskRequest> requests_;
};

inline bool waitForPhoto(rawlab::DevelopController& ctrl) {
    return QTest::qWaitFor([&] {
        return !ctrl.busy() && ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.worker().waitForIdle(0);
    }, 20000);
}

inline QQuickItem* findVisualItem(QQuickItem* root, const QString& name) {
    if (root == nullptr || root->objectName() == name) return root;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* hit = findVisualItem(child, name)) return hit;
    }
    return nullptr;
}

// 真实主窗口里打开一张照片并停在蒙版工具，用窗口收到的鼠标和键盘事件操作；自动保存照常开着。
struct SubjectWindow {
    explicit SubjectWindow(rawlab::SubjectMaskServices services = {}) {
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine, [this](const QList<QQmlError>& list) { warnings += list; });
        engine.loadFromModule("RawLabLinux", "Main");
        window = engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        if (!window) return;
        ctrl = window->property("controller").value<rawlab::DevelopController*>();
        lt = ctrl->localTools();
        if (!services.core) services.core = core;
        lt->subject()->setServices(std::move(services));
        overlay = window->findChild<rawlab::LocalToolsOverlayItem*>(QStringLiteral("localToolsOverlayItem"));
        ctrl->setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        ctrl->setPreviewLongEdge(256);
        ctrl->openFile(photo);
        window->property("inspectorDock").value<QObject*>()->setProperty("activeGroup", QStringLiteral("masks"));
        window->requestActivate();
        ready = overlay && QTest::qWaitForWindowActive(window) && waitForPhoto(*ctrl);
    }

    rawlab::SubjectMaskController& subject() const { return *lt->subject(); }
    QQuickItem* item(const char* name) const {
        const QString key = QString::fromLatin1(name);
        auto* found = window->findChild<QQuickItem*>(key);
        return found ? found : findVisualItem(window->contentItem(), key);
    }
    bool visible(const char* name) const {
        const QQuickItem* found = item(name);
        return found && found->isVisible();
    }
    QString text(const char* name) const { return visible(name) ? item(name)->property("text").toString() : QString(); }
    static QPoint center(const QQuickItem* target) { return target->mapToScene({target->width() / 2, target->height() / 2}).toPoint(); }
    bool click(const char* name) const {
        if (!visible(name) || !item(name)->isEnabled()) return false;
        reveal(item(name));
        QTest::mouseClick(window, Qt::LeftButton, {}, center(item(name)));
        return true;
    }
    // 滚动到看得见的地方；抓图会先完成布局，位置才是对的。
    void reveal(QQuickItem* target) const {
        (void)window->grabWindow();
        for (QQuickItem* area = target->parentItem(); area; area = area->parentItem()) {
            if (!area->property("contentY").isValid()) continue;
            const qreal limit = std::max(0.0, area->property("contentHeight").toReal() - area->height());
            const qreal y = target->mapToItem(area, QPointF()).y() + area->property("contentY").toReal() - area->height() / 2;
            if (target->mapToItem(area, QPointF()).y() < 0.0 || target->mapToItem(area, QPointF(0, target->height())).y() > area->height()) {
                area->setProperty("contentY", std::clamp(y, 0.0, limit));
            }
        }
        (void)window->grabWindow();
    }
    QPoint at(const QPointF& norm) const {
        const QRectF r = overlay->imageBounds();
        return overlay->mapToScene({r.x() + norm.x() * r.width(), r.y() + norm.y() * r.height()}).toPoint();
    }
    void press(const QPointF& norm) const { QTest::mousePress(window, Qt::LeftButton, {}, at(norm)); }
    void move(const QPointF& from, const QPointF& to) const {
        for (int i = 1; i <= 8; ++i) QTest::mouseMove(window, at(from + (to - from) * (i / 8.0)));
    }
    void release(const QPointF& norm) const { QTest::mouseRelease(window, Qt::LeftButton, {}, at(norm)); }

    const std::vector<rawlab::LocalMaskLayerState>& layers() const { return lt->maskStack().layers; }
    // 写进磁盘的蒙版。
    rawlab::LocalMaskStackState stored() const {
        rawlab::EditStoreBridge store;
        store.setDataDir(tmp.filePath(QStringLiteral("data")));
        rawlab::DarkroomState state;
        const rawlab::CatalogRepository catalog;
        return store.loadPhotoEdit(photo, catalog, state) ? state.params.localMasks : rawlab::LocalMaskStackState{};
    }

    QTemporaryDir tmp;
    QString photo = createPhoto(tmp.filePath(QStringLiteral("photo.png")));
    std::shared_ptr<FakeSubjectCore> core = std::make_shared<FakeSubjectCore>();
    QList<QQmlError> warnings;
    QQmlApplicationEngine engine;
    QQuickWindow* window = nullptr;
    rawlab::DevelopController* ctrl = nullptr;
    rawlab::LocalToolsController* lt = nullptr;
    rawlab::LocalToolsOverlayItem* overlay = nullptr;
    bool ready = false;
};

}  // namespace subject_test
