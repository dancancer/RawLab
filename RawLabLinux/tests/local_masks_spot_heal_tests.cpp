#include <QtTest/QtTest>

#include "Agent/AgentMaskMapper.h"
#include "Agent/AgentParameterMapper.h"
#include "Bridge/CatalogModels.h"
#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/LocalizedText.h"
#include "Bridge/LocalTools/LocalMaskTypes.h"
#include "Bridge/LocalTools/SpotHealTypes.h"
#include "Bridge/Rfb1Encoder.h"
#include "Bridge/Workflow/AdjustmentTransferBridge.h"
#include "Bridge/Workflow/WorkflowController.h"
#include "Viewport/LocalToolsOverlayItem.h"
#include "sony2fuji_c.h"
#include "sony2fuji_raster_mask.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>

#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>

namespace {

QString fixturePath(const QString& rel) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/") + rel);
}

QString createSyntheticTestPng(const QString& path, int w = 320, int h = 200) {
    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (x < w / 2) {
                img.setPixelColor(x, y, QColor(36, 72, 184, 255));
            } else {
                img.setPixelColor(x, y, QColor(200, 118, 48, 255));
            }
        }
    }
    // Bright white spot blemish at (0.75, 0.50)
    const int cx = (w * 3) / 4;
    const int cy = h / 2;
    for (int y = cy - 7; y <= cy + 7; ++y) {
        for (int x = cx - 7; x <= cx + 7; ++x) {
            if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= 49) {
                img.setPixelColor(x, y, QColor(250, 250, 250, 255));
            }
        }
    }
    img.save(path, "PNG");
    return path;
}

double patchMeanLuma(const QImage& img, double nx, double ny, int r = 3) {
    const int cx = std::clamp(static_cast<int>(std::lround(nx * (img.width() - 1))), 0, img.width() - 1);
    const int cy = std::clamp(static_cast<int>(std::lround(ny * (img.height() - 1))), 0, img.height() - 1);
    double sum = 0.0;
    int count = 0;
    for (int y = std::max(0, cy - r); y <= std::min(img.height() - 1, cy + r); ++y) {
        for (int x = std::max(0, cx - r); x <= std::min(img.width() - 1, cx + r); ++x) {
            const QColor c = img.pixelColor(x, y);
            sum += (c.red() + c.green() + c.blue()) / 3.0;
            ++count;
        }
    }
    return count > 0 ? sum / count : 0.0;
}

rawlab::LocalMaskStackState buildRichLocalMaskStack() {
    rawlab::LocalMaskStackState stack{};

    rawlab::LocalMaskLayerState layer1{};
    layer1.id = "layer_geo";
    layer1.name = "天空与主体";
    layer1.amount = 85.0f;

    rawlab::MaskComponentState lin{};
    lin.id = "c_lin";
    lin.kind = rawlab::MaskComponentKind::LinearGradient;
    lin.op = rawlab::MaskBooleanOp::Add;
    lin.linear.start = {0.5f, 0.1f};
    lin.linear.end = {0.5f, 0.7f};
    lin.linear.feather = 80.0f;
    layer1.components.push_back(lin);

    rawlab::MaskComponentState rad{};
    rad.id = "c_rad";
    rad.kind = rawlab::MaskComponentKind::RadialGradient;
    rad.op = rawlab::MaskBooleanOp::Subtract;
    rad.radial.center = {0.5f, 0.5f};
    rad.radial.radiusX = 0.25f;
    rad.radial.radiusY = 0.18f;
    rad.radial.rotationDeg = 18.0f;
    rad.radial.feather = 45.0f;
    rad.radial.midpoint = 55.0f;
    layer1.components.push_back(rad);

    rawlab::MaskComponentState br{};
    br.id = "c_br";
    br.kind = rawlab::MaskComponentKind::Brush;
    br.op = rawlab::MaskBooleanOp::Add;
    rawlab::BrushStrokeParams st{};
    st.radius = 0.04f;
    st.feather = 60.0f;
    st.flow = 85.0f;
    st.density = 95.0f;
    st.autoMask = true;
    st.points = {{0.2f, 0.2f}, {0.3f, 0.25f}, {0.4f, 0.3f}};
    br.brush.strokes.push_back(st);
    layer1.components.push_back(br);

    layer1.adjustments.exposureEv = 1.25f;
    layer1.adjustments.contrast = 0.25f;
    layer1.adjustments.highlights = -0.35f;
    layer1.adjustments.shadows = 0.40f;
    layer1.adjustments.blackPoint = -0.10f;
    layer1.adjustments.whitePoint = 0.15f;
    layer1.adjustments.temperature = 14.0f;
    layer1.adjustments.tint = -6.0f;
    layer1.adjustments.saturation = 0.20f;
    layer1.adjustments.hueShift = 12.0f;
    layer1.adjustments.texture = 0.30f;
    layer1.adjustments.clarity = 0.22f;
    layer1.adjustments.dehaze = 0.18f;
    layer1.adjustments.sharpening = 0.25f;
    layer1.adjustments.denoise = 0.30f;
    layer1.adjustments.toneCurve.mode = rawlab::ToneCurveMode::Custom;
    layer1.adjustments.toneCurve.points = {{0.05, 0.02}, {0.50, 0.62}, {0.95, 0.98}};
    stack.layers.push_back(layer1);

    rawlab::LocalMaskLayerState layer2{};
    layer2.id = "layer_range";
    layer2.name = "Range Protect";
    rawlab::MaskComponentState lum{};
    lum.id = "c_lum";
    lum.kind = rawlab::MaskComponentKind::LuminanceRange;
    lum.luminanceRange = {0.4f, 0.9f, 0.1f, 0.05f};
    layer2.components.push_back(lum);

    rawlab::MaskComponentState cr{};
    cr.id = "c_col";
    cr.kind = rawlab::MaskComponentKind::ColorRange;
    cr.op = rawlab::MaskBooleanOp::Intersect;
    cr.colorRange = {215.0f, 0.6f, 0.45f, 55.0f, 40.0f, 50.0f, 60.0f};
    layer2.components.push_back(cr);

    rawlab::MaskComponentState lsp{};
    lsp.id = "c_lsp";
    lsp.kind = rawlab::MaskComponentKind::LowSatProtect;
    lsp.op = rawlab::MaskBooleanOp::Subtract;
    lsp.lowSatProtect = {0.3f, 0.2f, 80.0f};
    layer2.components.push_back(lsp);

    layer2.adjustments.saturation = -0.30f;
    stack.layers.push_back(layer2);
    return stack.normalized();
}

rawlab::SpotHealStackState buildRichSpotHealStack() {
    rawlab::SpotHealStackState stack{};
    rawlab::SpotHealItemState c{};
    c.id = "spot_c1";
    c.mode = rawlab::SpotHealMode::Heal;
    c.shape = rawlab::SpotHealShape::Circle;
    c.sourceMode = rawlab::SpotHealSourceMode::Auto;
    c.radius = 0.022f;
    c.feather = 55.0f;
    c.opacity = 100.0f;
    c.target = {0.75f, 0.50f};
    stack.items.push_back(c);

    rawlab::SpotHealItemState s{};
    s.id = "spot_s1";
    s.mode = rawlab::SpotHealMode::Clone;
    s.shape = rawlab::SpotHealShape::Stroke;
    s.sourceMode = rawlab::SpotHealSourceMode::Manual;
    s.radius = 0.015f;
    s.feather = 40.0f;
    s.opacity = 90.0f;
    s.target = {0.30f, 0.40f};
    s.source = {0.60f, 0.40f};
    s.points = {{0.30f, 0.40f}, {0.35f, 0.42f}, {0.40f, 0.45f}};
    stack.items.push_back(s);
    return stack.normalized();
}

// 左半为 0、右半为 255，中间 16 列线性过渡。
QString encodeRampMask(int width, int height) {
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            pixels[static_cast<size_t>(y) * width + x] =
                static_cast<uint8_t>(std::clamp((x - width / 2 + 8) * 16, 0, 255));
        }
    }
    char* data = nullptr;
    const int32_t status = sony2fuji_raster_mask_encode(
        pixels.data(), static_cast<uint32_t>(width), static_cast<uint32_t>(height), static_cast<size_t>(width), &data);
    const QString out = status == 0 ? QString::fromLatin1(data) : QString();
    sony2fuji_raster_mask_free(data);
    return out;
}

QJsonObject rasterObject(int width, int height, const QString& data) {
    return QJsonObject{
        {QStringLiteral("width"), width}, {QStringLiteral("height"), height},
        {QStringLiteral("encoding"), QStringLiteral("zlib-r8")}, {QStringLiteral("data"), data},
        {QStringLiteral("source"), QStringLiteral("apple-vision/subject/1")}
    };
}

QJsonObject rampRaster() {
    static const QString data = encodeRampMask(96, 60);
    return rasterObject(96, 60, data);
}

QJsonObject rasterMasks(const QJsonObject& raster) {
    const QJsonObject component{
        {QStringLiteral("id"), QStringLiteral("c1")}, {QStringLiteral("kind"), QStringLiteral("raster")},
        {QStringLiteral("op"), QStringLiteral("add")}, {QStringLiteral("enabled"), true},
        {QStringLiteral("inverted"), false}, {QStringLiteral("opacity"), 100.0},
        {QStringLiteral("raster"), raster}
    };
    const QJsonObject layer{
        {QStringLiteral("id"), QStringLiteral("subject")}, {QStringLiteral("name"), QStringLiteral("主体")},
        {QStringLiteral("enabled"), true}, {QStringLiteral("inverted"), false}, {QStringLiteral("amount"), 100.0},
        {QStringLiteral("components"), QJsonArray{component}},
        {QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("exposure_ev"), -2.0}}}
    };
    return QJsonObject{{QStringLiteral("layers"), QJsonArray{layer}}};
}

QJsonObject withRasterField(QJsonObject raster, const char* key, const QJsonValue& value) {
    raster.insert(QString::fromLatin1(key), value);
    return raster;
}

QJsonObject firstComponent(const QJsonObject& masks) {
    return masks.value(QStringLiteral("layers")).toArray().at(0).toObject()
        .value(QStringLiteral("components")).toArray().at(0).toObject();
}

QJsonObject firstRaster(const QJsonObject& masks) {
    return firstComponent(masks).value(QStringLiteral("raster")).toObject();
}

bool runCoreCli(const QStringList& args, QString& outError) {
    const QDir buildDir(QStringLiteral(RAWLAB_LUTOOLS_BUILD_DIR));
    QString cli = buildDir.filePath(QStringLiteral("bin/sony2fuji"));
    if (!QFileInfo(cli).isExecutable()) cli = buildDir.filePath(QStringLiteral("sony2fuji"));
    QProcess proc;
    // 与应用用同一份胶片数据；构建目录里的命令行工具自己找不到它。
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("RAWLAB_ANALOG_ASSETS_DIR"),
               QDir(QStringLiteral(RAWLAB_SOURCE_ROOT)).filePath(QStringLiteral("Shared/AnalogAssets")));
    proc.setProcessEnvironment(env);
    proc.start(cli, args);
    if (proc.waitForFinished(60000) && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) return true;
    outError = proc.errorString() + QString::fromUtf8(proc.readAllStandardOutput() + proc.readAllStandardError());
    return false;
}

bool writeJsonFile(const QString& path, const QJsonObject& obj) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(QJsonDocument(obj).toJson()) > 0;
}

// 由核心命令行写入照片编辑，与自动修图、其他代理写入的记录相同。
bool writeEditWithCoreCli(
    const QTemporaryDir& tmp, const QString& dataDir, const QString& photo, bool isRaster,
    const QJsonObject& masks, QString& outError, int processingVersion = 4
) {
    const QString request = tmp.filePath(QStringLiteral("sync.json"));
    return writeJsonFile(request, QJsonObject{
               {QStringLiteral("data_dir"), dataDir}, {QStringLiteral("photo_path"), photo},
               {QStringLiteral("is_raster"), isRaster},
               {QStringLiteral("adjustments"), QJsonObject{
                   {QStringLiteral("processing_version"), processingVersion}, {QStringLiteral("local_masks"), masks}}}}) &&
           runCoreCli({QStringLiteral("--sync-photo-edit"), QStringLiteral("--request"), request, QStringLiteral("--json")}, outError);
}

QImage exportWithCoreCli(const QTemporaryDir& tmp, QJsonObject recipe, QString& outError, bool jpeg = false) {
    const QString recipePath = tmp.filePath(QStringLiteral("recipe.json"));
    const QString outPath = tmp.filePath(jpeg ? QStringLiteral("core.jpg") : QStringLiteral("core.png"));
    QFile::remove(outPath);
    QJsonObject output{{QStringLiteral("path"), outPath}, {QStringLiteral("color_space"), QStringLiteral("srgb")},
                       {QStringLiteral("format"), jpeg ? QStringLiteral("jpeg") : QStringLiteral("png")}};
    if (jpeg) output.insert(QStringLiteral("jpeg_quality"), 100);
    recipe.insert(QStringLiteral("output"), output);
    if (!writeJsonFile(recipePath, recipe) ||
        !runCoreCli({QStringLiteral("--recipe"), recipePath, QStringLiteral("--json")}, outError)) {
        return {};
    }
    return QImage(outPath);
}

QJsonObject handWrittenRecipe(const QString& photo, bool isRaster, const QJsonObject& masks, double ev = 0.0) {
    QJsonObject edits{{QStringLiteral("exposure"), QJsonObject{
        {QStringLiteral("mode"), isRaster ? QStringLiteral("sensor") : QStringLiteral("preview")}, {QStringLiteral("ev"), ev}}}};
    if (!masks.isEmpty()) edits.insert(QStringLiteral("local_masks"), masks);
    return QJsonObject{
        {QStringLiteral("schema_version"), 28},
        {QStringLiteral("processing"), QJsonObject{{QStringLiteral("family"), QStringLiteral("rawlab")},
            {QStringLiteral("version"), 4}, {QStringLiteral("quality"), QStringLiteral("standard")}}},
        {QStringLiteral("input"), QJsonObject{{QStringLiteral("path"), photo},
            {QStringLiteral("type"), isRaster ? QStringLiteral("raster") : QStringLiteral("raw")}}},
        {QStringLiteral("edits"), edits}
    };
}

struct ImageDiff {
    int max = 256;
    double mean = 256.0;
};

ImageDiff imageDiff(const QImage& aIn, const QImage& bIn) {
    if (aIn.isNull() || aIn.size() != bIn.size()) return {};
    const QImage a = aIn.convertToFormat(QImage::Format_RGBA8888);
    const QImage b = bIn.convertToFormat(QImage::Format_RGBA8888);
    ImageDiff out{0, 0.0};
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width() * 4; ++x) {
            const int d = std::abs(int(a.constScanLine(y)[x]) - int(b.constScanLine(y)[x]));
            out.max = std::max(out.max, d);
            out.mean += d;
        }
    }
    out.mean /= double(a.width()) * a.height() * 4.0;
    return out;
}

class StoreHandle {
public:
    explicit StoreHandle(const QString& dataDir) {
        (void)sony2fuji_store_open(dataDir.toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store_);
    }
    ~StoreHandle() { sony2fuji_store_close(store_); }

    QJsonObject record(const QString& photo) const {
        int32_t found = 0;
        sony2fuji_blob blob{};
        const QByteArray key = QFileInfo(photo).canonicalFilePath().toUtf8();
        QJsonObject out;
        if (sony2fuji_edits_get(store_, key.constData(), 1, &found, &blob) == SONY2FUJI_STATUS_OK && found != 0) {
            out = QJsonDocument::fromJson(QByteArray(static_cast<const char*>(blob.data), qsizetype(blob.size_bytes))).object();
        }
        sony2fuji_release_blob(&blob);
        return out;
    }
    bool write(const QString& photo, QJsonObject record) {
        // 命令行写入时附带的原始副本优先于记录本身，不去掉的话客户端读不到这里的改动。
        record.remove(QStringLiteral("unknown_slices"));
        return sony2fuji_edits_upsert(store_, QFileInfo(photo).canonicalFilePath().toUtf8().constData(),
                                      QJsonDocument(record).toJson(QJsonDocument::Compact).constData()) == SONY2FUJI_STATUS_OK;
    }

private:
    sony2fuji_store* store_ = nullptr;
};

QJsonObject storedSettings(const QString& dataDir, const QString& photo) {
    return StoreHandle(dataDir).record(photo).value(QStringLiteral("state")).toObject().value(QStringLiteral("settings")).toObject();
}

QByteArray rfb1Record(const std::vector<uint8_t>& frame, uint16_t wanted) {
    const auto u16 = [&](size_t at) { return uint32_t(frame[at]) | uint32_t(frame[at + 1]) << 8; };
    for (size_t at = 16u; at + 8u <= frame.size();) {
        const size_t length = u16(at + 4u) | size_t(u16(at + 6u)) << 16;
        if (u16(at) == wanted) return QByteArray(reinterpret_cast<const char*>(frame.data() + at + 8u), qsizetype(length));
        at += 8u + length;
    }
    return {};
}

QQuickItem* findVisualItem(QQuickItem* root, const QString& objectName) {
    if (root == nullptr || root->objectName() == objectName) return root;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* hit = findVisualItem(child, objectName)) return hit;
    }
    return nullptr;
}

bool waitForSettledPhoto(rawlab::DevelopController& ctrl) {
    return QTest::qWaitFor([&] {
        return !ctrl.busy() && ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.worker().waitForIdle(0);
    }, 20000);
}

// 每提交一次照片渲染，参数序号加一；叠加层和取样不计。
quint64 photoRendersDuring(rawlab::DevelopController& ctrl, const std::function<void()>& edit) {
    const quint64 before = ctrl.currentParamEpoch();
    edit();
    return waitForSettledPhoto(ctrl) ? ctrl.currentParamEpoch() - before : ~quint64{0};
}

// 渲染线程停下后，把它排进事件队列的结果也处理完。
bool drainWorker(rawlab::DevelopController& ctrl) {
    const bool idle = ctrl.worker().waitForIdle(20000);
    QCoreApplication::processEvents();
    return idle;
}

void paintStroke(rawlab::LocalToolsController* lt, double y) {
    lt->beginBrushStroke(0.15, y);
    for (int i = 1; i <= 8; ++i) {
        lt->appendBrushPoint(0.15 + 0.03 * i, y);
        QTest::qWait(5);
    }
    lt->endBrushStroke();
}

// 换一次预览尺寸再换回来，得到同一份编辑重新完整渲染的画面。
QImage rerenderedPhoto(rawlab::DevelopController& ctrl) {
    const int edge = ctrl.previewLongEdge();
    ctrl.setPreviewLongEdge(edge / 2);
    ctrl.setPreviewLongEdge(edge);
    return waitForSettledPhoto(ctrl) ? ctrl.latestFrame()->image : QImage();
}

bool showsText(const QQuickItem* root, const QString& text) {
    if (root == nullptr || !root->isVisible()) return false;
    if (root->property("text").toString() == text) return true;
    const auto children = root->childItems();
    return std::any_of(children.cbegin(), children.cend(), [&](const QQuickItem* c) { return showsText(c, text); });
}

// 真实主窗口里打开一张照片，用窗口收到的鼠标和键盘事件操作画布；自动保存照常开着。
struct CanvasWindow {
    CanvasWindow() {
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
        window = engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        if (!window) return;
        ctrl = window->property("controller").value<rawlab::DevelopController*>();
        lt = ctrl->localTools();
        overlay = window->findChild<rawlab::LocalToolsOverlayItem*>(QStringLiteral("localToolsOverlayItem"));
        ctrl->setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        ctrl->setPreviewLongEdge(256);
        ctrl->openFile(photo);
        window->requestActivate();
        ready = overlay && QTest::qWaitForWindowActive(window) && waitForSettledPhoto(*ctrl);
    }

    QPoint at(const QPointF& norm) const {
        const QRectF r = overlay->imageBounds();
        return overlay->mapToScene({r.x() + norm.x() * r.width(), r.y() + norm.y() * r.height()}).toPoint();
    }
    void press(const QPoint& p, Qt::MouseButton button = Qt::LeftButton) const { QTest::mousePress(window, button, {}, p); }
    void release(const QPoint& p, Qt::MouseButton button = Qt::LeftButton) const { QTest::mouseRelease(window, button, {}, p); }
    void hold(const QPointF& from, const QPointF& to) const {
        press(at(from));
        for (int i = 1; i <= 4; ++i) QTest::mouseMove(window, at(from + (to - from) * (i / 4.0)));
    }
    void key(Qt::Key k, Qt::KeyboardModifiers mods = {}) const { QTest::keyClick(window, k, mods); }

    QByteArray edit() const {
        const auto& p = ctrl->darkroomState().params;
        return QJsonDocument(QJsonArray{p.localMasks.toJson(), p.spotHeal.toJson()}).toJson(QJsonDocument::Compact);
    }
    QByteArray stored(const QString& path = {}) const {
        const QJsonObject s = storedSettings(tmp.filePath(QStringLiteral("data")), path.isEmpty() ? photo : path);
        return QJsonDocument(QJsonArray{
            rawlab::LocalMaskStackState::fromJson(s.value(QStringLiteral("localMasks")).toObject()).toJson(),
            rawlab::SpotHealStackState::fromJson(s.value(QStringLiteral("spotHeal")).toObject()).toJson()
        }).toJson(QJsonDocument::Compact);
    }
    // 等到这份编辑已写盘，照片和蒙版区域也都是最新的。
    bool settle() const {
        return ctrl->drainPendingSaves() && waitForSettledPhoto(*ctrl) && drainWorker(*ctrl) && stored() == edit();
    }

    // 提亮的线性渐变、径向渐变或画过一笔的笔刷（kind 同 MaskComponentKind），-1 是两个污点。
    void add(int kind) const {
        if (kind < 0) {
            lt->setActiveTool(rawlab::LocalToolsController::ToolSpotHeal);
            (void)lt->addSpotCircle(0.75, 0.5);
            (void)lt->addSpotCircle(0.2, 0.8);
            lt->moveSpotSource(0, 0.6, 0.2, false);
            lt->setSelectedSpotIndex(0);
            return;
        }
        (void)lt->addLayerWithComponent(kind);
        if (kind == static_cast<int>(rawlab::MaskComponentKind::Brush)) paintStroke(lt, 0.2);
        lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 2.0, false);
    }

    bool open(const QString& path) const {
        ctrl->openFile(path);
        return waitForSettledPhoto(*ctrl);
    }

    QTemporaryDir tmp;
    QString photo = createSyntheticTestPng(tmp.filePath(QStringLiteral("photo.png")));
    QQmlApplicationEngine engine;
    QQuickWindow* window = nullptr;
    rawlab::DevelopController* ctrl = nullptr;
    rawlab::LocalToolsController* lt = nullptr;
    rawlab::LocalToolsOverlayItem* overlay = nullptr;
    bool ready = false;
};

}  // namespace

class LocalMasksSpotHealTests : public QObject {
    Q_OBJECT

private slots:
    void testBoundsUtf8BudgetAndProjection();
    void testRfb1LiveSessionCommitAndReset();
    void testCanonicalRecipeAndNativeStoreRoundTrip();
    void testRealWorkerMaskOverlayEyedropperSpotHealAndUndo();
    void testQmlMainShortcutsOverlayDragsUngrabAndL10n();
    void testV2InterrogateRegressions();
    void testRasterMaskWireFormatAndSchema();
    void testRasterMaskFromCoreCliSurvivesStoreRoundTrips();
    void testRasterMaskPixelsMatchCore();
    void testRasterMaskEditsUndoCopyPasteAndBudget();
    void testDamagedRasterMaskIsRejectedOrKeptVerbatim();
    void testAgentsEditImageMasksWithoutTheirData();
    void testAgentMaskIdsAndListsNextToImageMasks();
    void testAgentEditsWithoutImageMasksStayAsTheyWere();
    void testReplaceModePreservesUserWork();
    void testShorthandMaskAdjustmentsPreserveUnnamedSlidersAndToneCurve();
    void testImageMaskRefusalsLocalizedInUiAndEnglishInProtocol();
    void testWholePhotoImageMaskRectMatchesCoreStoreContract();
    void testRandomInterleavedAgentAndUserEditsInvariant();
    void testRasterMaskPanelNamesItWithoutOfferingToCreateIt();
    void testStrokeRendersThePhotoOnlyWhenTheLayerHasAnEffect_data();
    void testStrokeRendersThePhotoOnlyWhenTheLayerHasAnEffect();
    void testImageMasksOfIdleLayersCountAsPhotoChanges();
    void testIdleMaskEditsKeepHistorySavesAndLaterRendersCorrect();
    void testStrokeWithEffectShowsFramesAndCoalescesToTheNewest();
    void testDevelopingIndicatorIgnoresInteractionAndShortRenders();
    void testIdleMaskEditsRetryAPhotoThatFailedToRender_data();
    void testIdleMaskEditsRetryAPhotoThatFailedToRender();
    void testBeforeViewIsBusyUntilTheEditedPhotoIsNoLongerDue();
    void testBeforeViewDoesNotStandInForTheEditedPhoto();
    void testEscapeDuringADragPutsEverythingBack_data();
    void testEscapeDuringADragPutsEverythingBack();
    void testClickingAHandleChangesNothing_data();
    void testClickingAHandleChangesNothing();
    void testEscapeKeepsTheOldestUndoStep();
    void testADragIsNotSavedBeforeTheRelease();
    void testEscapeTakesBackAHalfDragBeingSaved();
    void testInterruptedDragsLeaveNothingOpen();
    void testADragStaysOnItsPhoto_data();
    void testADragStaysOnItsPhoto();
    void testASliderDragStaysOnItsPhoto();
    void testAHeldHandleLeavesAnEditSavedElsewhereAlone();
    void testEscapeTakesOverAnEditSavedElsewhereDuringTheDrag();
    void testMaskAmountChangesTheMaskArea();
};

void LocalMasksSpotHealTests::testBoundsUtf8BudgetAndProjection() {
    // 1. UTF-8 safe truncation and control char stripping
    const std::string cjk = "局部蒙版测试\x01\x7F名称";
    const std::string trunc = rawlab::sanitizeLocalEditUtf8(cjk, 10u);
    QVERIFY(trunc.size() <= 10u);
    QCOMPARE(trunc, std::string("局部蒙"));  // 3 * 3 bytes = 9 bytes, never splits 4th char
    QVERIFY(trunc.find('\x01') == std::string::npos);

    // 2. ColorRange hue wrapping (< 360.0f) & LuminanceRange ordering & Radial min radius
    rawlab::ColorRangeMaskParams cr{};
    cr.srcHue = 360.0f;
    QCOMPARE(cr.normalized().srcHue, 0.0f);
    cr.srcHue = -30.0f;
    QCOMPARE(cr.normalized().srcHue, 330.0f);

    rawlab::LuminanceRangeMaskParams lr{};
    lr.low = 0.8f;
    lr.high = 0.2f;
    const auto lrn = lr.normalized();
    QVERIFY(lrn.low <= lrn.high);
    QCOMPARE(lrn.low, 0.2f);
    QCOMPARE(lrn.high, 0.8f);

    rawlab::RadialGradientMaskParams rad{};
    rad.radiusX = 0.0f;
    rad.radiusY = -1.0f;
    const auto radn = rad.normalized();
    QVERIFY(radn.radiusX >= rawlab::kLocalMaskMinRadialRadius);
    QVERIFY(radn.radiusY >= rawlab::kLocalMaskMinRadialRadius);

    // 3. Cross-layer 32,768 brush point cap & 512 pts/stroke decimation
    rawlab::LocalMaskStackState huge{};
    for (int li = 0; li < 4; ++li) {
        rawlab::LocalMaskLayerState l{};
        l.id = "l_" + std::to_string(li);
        rawlab::MaskComponentState c{};
        c.id = "c_" + std::to_string(li);
        c.kind = rawlab::MaskComponentKind::Brush;
        for (int si = 0; si < 24; ++si) {
            rawlab::BrushStrokeParams st{};
            for (int pi = 0; pi < 600; ++pi) {
                st.points.push_back({static_cast<float>(pi) / 600.0f, 0.5f});
            }
            c.brush.strokes.push_back(std::move(st));
        }
        l.components.push_back(std::move(c));
        huge.layers.push_back(std::move(l));
    }
    const auto hugeNorm = huge.normalized();
    QVERIFY(hugeNorm.totalBrushPoints() <= rawlab::kLocalMaskMaxTotalBrushPoints);
    QVERIFY(hugeNorm.layers[0].components[0].brush.strokes[0].points.size() == rawlab::kLocalMaskMaxPointsPerStroke);

    // 4. SpotHeal JSON omits "source" on Auto & "points" on Circle while keeping valid C++ source
    rawlab::SpotHealItemState autoCircle{};
    autoCircle.sourceMode = rawlab::SpotHealSourceMode::Auto;
    autoCircle.shape = rawlab::SpotHealShape::Circle;
    autoCircle.source = {2.0f, -1.0f};
    const auto autoNorm = autoCircle.normalized();
    QVERIFY(autoNorm.source.x >= 0.0f && autoNorm.source.x <= 1.0f);
    QVERIFY(autoNorm.source.y >= 0.0f && autoNorm.source.y <= 1.0f);
    const QJsonObject autoJson = autoNorm.toJson();
    QVERIFY(!autoJson.contains(QStringLiteral("source")));
    QVERIFY(!autoJson.contains(QStringLiteral("points")));

    // 5. C ABI geometry projection + out-of-frame Jacobian extrapolation
    rawlab::GeometryState geom{};
    geom.cropX = 0.1;
    geom.cropY = 0.1;
    geom.cropWidth = 0.8;
    geom.cropHeight = 0.8;
    geom.straightenDegrees = 7.5;
    geom.perspectiveVertical = 0.12;
    const auto outMid = rawlab::projectSourceNormToOutputNorm(0.5, 0.5, 1600u, 1000u, geom);
    const auto backMid = rawlab::projectOutputNormToSourceNorm(outMid.x, outMid.y, 1600u, 1000u, geom);
    QVERIFY(std::abs(backMid.x - 0.5) < 0.01);
    QVERIFY(std::abs(backMid.y - 0.5) < 0.01);
    const auto outExt = rawlab::projectSourceNormToOutputNorm(-0.35, 1.35, 1600u, 1000u, geom);
    QVERIFY(std::isfinite(outExt.x) && std::isfinite(outExt.y));

    // 6. Off-center corner crop (excludes source center 0.5, 0.5) must extrapolate smoothly without raw-coord teleport
    rawlab::GeometryState cornerCrop{};
    cornerCrop.cropX = 0.0;
    cornerCrop.cropY = 0.0;
    cornerCrop.cropWidth = 0.4;
    cornerCrop.cropHeight = 0.4;
    const auto outInCrop = rawlab::projectSourceNormToOutputNorm(0.2, 0.2, 640u, 400u, cornerCrop);
    const auto outRight1 = rawlab::projectSourceNormToOutputNorm(0.6, 0.2, 640u, 400u, cornerCrop);
    const auto outRight2 = rawlab::projectSourceNormToOutputNorm(0.8, 0.2, 640u, 400u, cornerCrop);
    QVERIFY2(std::abs(outInCrop.x - 0.5) < 0.02, qPrintable(QString::number(outInCrop.x)));
    QVERIFY2(std::abs(outRight1.x - 1.5) < 0.05, qPrintable(QString::number(outRight1.x)));
    QVERIFY2(std::abs(outRight2.x - 2.0) < 0.05, qPrintable(QString::number(outRight2.x)));
    const double baseRadPx = rawlab::projectSourceNormRadiusToCanvas(0.2, 0.2, 0.04, 640u, 400u, rawlab::GeometryState{}, 640.0, 400.0);
    const double cropRadPx = rawlab::projectSourceNormRadiusToCanvas(0.2, 0.2, 0.04, 640u, 400u, cornerCrop, 640.0, 400.0);
    QVERIFY2(cropRadPx > baseRadPx * 2.1 && cropRadPx < baseRadPx * 2.9,
             qPrintable(QStringLiteral("base=%1 crop=%2").arg(baseRadPx).arg(cropRadPx)));

    // 7. LocalMaskLayerState::toJson unconditionally emits "adjustments" object (required by Windows ReadRequiredObject)
    rawlab::LocalMaskLayerState neutralLayer{};
    neutralLayer.id = "neutral_1";
    neutralLayer.name = "Neutral";
    const QJsonObject neutralJson = neutralLayer.toJson();
    QVERIFY(neutralJson.contains(QStringLiteral("adjustments")));
    QVERIFY(neutralJson.value(QStringLiteral("adjustments")).isObject());
}

void LocalMasksSpotHealTests::testRfb1LiveSessionCommitAndReset() {
    sony2fuji_session* session = nullptr;
    QCOMPARE(sony2fuji_session_create(&session), SONY2FUJI_STATUS_OK);
    QVERIFY(session != nullptr);

    rawlab::SessionCommitTracker tracker;
    rawlab::SdrDevelopParams p{};
    p.localMasks = buildRichLocalMaskStack();
    p.spotHeal = buildRichSpotHealStack();

    QCOMPARE(tracker.commit(session, p), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.fullSnapshotCount(), 1ull);

    // Incremental patch mutation
    p.localMasks.layers[0].adjustments.exposureEv = 1.75f;
    p.spotHeal.items[0].radius = 0.03f;
    QCOMPARE(tracker.commit(session, p), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.incrementalPatchCount(), 1ull);

    // Incremental null-blob reset to default
    p.localMasks.layers.clear();
    p.spotHeal.items.clear();
    QCOMPARE(tracker.commit(session, p), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.incrementalPatchCount(), 2ull);

    sony2fuji_session_destroy(session);
}

void LocalMasksSpotHealTests::testCanonicalRecipeAndNativeStoreRoundTrip() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dataDir = tmp.filePath(QStringLiteral("RawLabData"));
    const QString rawPhoto = tmp.filePath(QStringLiteral("sample.dng"));
    QVERIFY(QFile::copy(fixturePath(QStringLiteral("linear-lens.dng")), rawPhoto));
    const QString rasterPhoto = createSyntheticTestPng(tmp.filePath(QStringLiteral("sample.png")));

    rawlab::CatalogRepository catalog;
    rawlab::DarkroomState st{};
    st.params.localMasks = buildRichLocalMaskStack();
    st.params.spotHeal = buildRichSpotHealStack();
    st.preservedSettings.insert(QStringLiteral("cameraCalibration"), QJsonObject{{QStringLiteral("enabled"), true}});

    // Validate canonical recipe JSON unconditionally for both RAW and Raster
    for (bool isRaster : {false, true}) {
        rawlab::DarkroomState copy = st;
        copy.params.rasterInput = isRaster;
        rawlab::ExportOptions exp{};
        exp.outputPath = tmp.filePath(isRaster ? QStringLiteral("out_raster.jpg") : QStringLiteral("out_raw.jpg"));
        const std::string json = rawlab::buildCanonicalEditStateJson(copy, catalog, isRaster, isRaster ? rasterPhoto : rawPhoto, &exp);
        const QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(json)).object();
        QVERIFY(root.value(QStringLiteral("schema_version")).toInt() >= 22);
        QVERIFY(root.value(QStringLiteral("edits")).toObject().contains(QStringLiteral("local_masks")));
        QVERIFY(root.value(QStringLiteral("edits")).toObject().contains(QStringLiteral("spot_heal")));

        sony2fuji_blob errBlob{};
        const sony2fuji_status vSt = sony2fuji_edit_recipe_validate_json(json.c_str(), &errBlob);
        const QString errStr = (errBlob.data && errBlob.size_bytes > 0)
            ? QString::fromUtf8(static_cast<const char*>(errBlob.data), static_cast<qsizetype>(errBlob.size_bytes))
            : QString();
        sony2fuji_release_blob(&errBlob);
        QVERIFY2(vSt == SONY2FUJI_STATUS_OK, qPrintable(errStr));
    }

    // Native SQLite store round-trip + orthogonal key preservation
    rawlab::EditStoreBridge store;
    store.setDataDir(dataDir);
    QString err;
    QVERIFY2(store.savePhotoEdit(rawPhoto, st, false, &err), qPrintable(err));

    sony2fuji_store* nativeStore = nullptr;
    const QByteArray dirUtf8 = dataDir.toUtf8();
    QCOMPARE(sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &nativeStore), SONY2FUJI_STATUS_OK);
    sony2fuji_blob listBlob{};
    QCOMPARE(sony2fuji_edits_list(nativeStore, &listBlob), SONY2FUJI_STATUS_OK);
    const QJsonObject listObj = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(listBlob.data), static_cast<qsizetype>(listBlob.size_bytes))
    ).object();
    sony2fuji_release_blob(&listBlob);
    sony2fuji_store_close(nativeStore);
    QCOMPARE(listObj.value(QStringLiteral("unusable")).toArray().size(), 0);
    QVERIFY(!listObj.value(QStringLiteral("keys")).toArray().isEmpty());

    rawlab::DarkroomState loaded{};
    QVERIFY(store.loadPhotoEdit(rawPhoto, catalog, loaded, &err, true));
    QCOMPARE(loaded.params.localMasks, st.params.localMasks.normalized());
    QCOMPARE(loaded.params.spotHeal, st.params.spotHeal.normalized());
    QVERIFY(loaded.preservedSettings.value(QStringLiteral("cameraCalibration")).toObject().value(QStringLiteral("enabled")).toBool());

    // Master Recipe application must NOT clear/backfill localMasks or spotHeal
    rawlab::DevelopController ctrl;
    ctrl.setDataDir(dataDir);
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.openFile(rawPhoto);
    QVERIFY(ctrl.worker().waitForIdle(10000));
    QCoreApplication::processEvents();
    QCOMPARE(ctrl.localTools()->layerCount(), 2);
    QCOMPARE(ctrl.localTools()->spotCount(), 2);
    QVERIFY(!catalog.masterRecipes().empty());
    ctrl.applyMasterRecipe(catalog.masterRecipes().front().id);
    QCOMPARE(ctrl.localTools()->layerCount(), 2);
    QCOMPARE(ctrl.localTools()->spotCount(), 2);

    // Clearing all local tools on a v22 edit (without orthogonal keys) deletes the neutral record cleanly
    rawlab::DarkroomState v22Only{};
    v22Only.params.localMasks = buildRichLocalMaskStack();
    QVERIFY2(store.savePhotoEdit(rasterPhoto, v22Only, true, &err), qPrintable(err));
    rawlab::DarkroomState v22Loaded{};
    QVERIFY(store.loadPhotoEdit(rasterPhoto, catalog, v22Loaded, &err, true));
    QCOMPARE(v22Loaded.preservedSettings.value(QStringLiteral("schemaVersion")).toInt(), 22);
    v22Loaded.params.localMasks.layers.clear();
    v22Loaded.params.spotHeal.items.clear();
    QVERIFY2(store.savePhotoEdit(rasterPhoto, v22Loaded, true, &err), qPrintable(err));
    rawlab::DarkroomState afterClear{};
    QVERIFY(!store.loadPhotoEdit(rasterPhoto, catalog, afterClear, &err, true));
}

void LocalMasksSpotHealTests::testRealWorkerMaskOverlayEyedropperSpotHealAndUndo() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString pngPath = createSyntheticTestPng(tmp.filePath(QStringLiteral("synthetic.png")));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.openFile(pngPath);
    QVERIFY(ctrl.worker().waitForIdle(10000));
    QCoreApplication::processEvents();
    QVERIFY(ctrl.latestFrame() != nullptr);

    const QImage baseImg = ctrl.latestFrame()->image;
    const double baseLeftLuma = patchMeanLuma(baseImg, 0.25, 0.50);
    const double baseRightLuma = patchMeanLuma(baseImg, 0.92, 0.50);
    const double baseBlemishLuma = patchMeanLuma(baseImg, 0.75, 0.50, 2);
    QVERIFY(baseBlemishLuma > 220.0);

    auto* lt = ctrl.localTools();
    QSignalSpy overlaySpy(lt, &rawlab::LocalToolsController::overlayImageChanged);

    // 1. Add Radial mask centered on left blue half + boost local exposure +2.5 EV
    const int li = lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::RadialGradient));
    QCOMPARE(li, 0);
    lt->setRadialParams(0, 0, 0.25, 0.50, 0.16, 0.30, 0.0, 25.0, 50.0, false);
    lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 2.5, false);
    QVERIFY(ctrl.worker().waitForIdle(10000));
    QCoreApplication::processEvents();

    const QImage maskedImg = ctrl.latestFrame()->image;
    const double maskedLeftLuma = patchMeanLuma(maskedImg, 0.25, 0.50);
    const double maskedRightLuma = patchMeanLuma(maskedImg, 0.92, 0.50);
    QVERIFY2(maskedLeftLuma > baseLeftLuma + 35.0,
             qPrintable(QStringLiteral("Expected local boost: base=%1 masked=%2").arg(baseLeftLuma).arg(maskedLeftLuma)));
    QVERIFY2(std::abs(maskedRightLuma - baseRightLuma) < 3.0,
             qPrintable(QStringLiteral("Unmasked area drifted: base=%1 masked=%2").arg(baseRightLuma).arg(maskedRightLuma)));

    // 2. Verify magenta RGBA8 C ABI mask overlay
    QVERIFY(overlaySpy.count() > 0);
    const QImage overlayImg = lt->maskOverlayImage();
    QVERIFY(!overlayImg.isNull());
    const QColor insideOv = overlayImg.pixelColor(overlayImg.width() / 4, overlayImg.height() / 2);
    const QColor outsideOv = overlayImg.pixelColor((overlayImg.width() * 9) / 10, overlayImg.height() / 2);
    QVERIFY2(insideOv.alpha() > 40 && insideOv.red() > 150,
             qPrintable(QStringLiteral("Expected magenta overlay inside mask: rgba(%1,%2,%3,%4)")
                            .arg(insideOv.red()).arg(insideOv.green()).arg(insideOv.blue()).arg(insideOv.alpha())));
    QCOMPARE(outsideOv.alpha(), 0);

    // 3. Range eyedropper sample on left blue patch (with localMasks cleared so +2.5 EV does not pollute sample)
    const int colorLayerIdx = lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::ColorRange));
    QCOMPARE(colorLayerIdx, 1);
    QSignalSpy sampleSpy(lt, &rawlab::LocalToolsController::rangeSampleReady);
    lt->sampleRangeAtOutputNorm(0.25, 0.50);
    QVERIFY(ctrl.worker().waitForIdle(10000));
    QCoreApplication::processEvents();
    QCOMPARE(sampleSpy.count(), 1);
    const QVariantMap crMap = lt->selectedComponent().value(QStringLiteral("colorRange")).toMap();
    const double sampledHue = crMap.value(QStringLiteral("srcHue")).toDouble();
    const double sampledBright = crMap.value(QStringLiteral("srcLuminance")).toDouble();
    QVERIFY2(sampledHue >= 200.0 && sampledHue <= 245.0,
             qPrintable(QStringLiteral("Expected blue hue ~225 deg, got %1").arg(sampledHue)));
    QVERIFY2(sampledBright >= 0.65 && sampledBright <= 0.80,
             qPrintable(QStringLiteral("Expected HSB brightness ~0.72 (not Rec.709 luma ~0.28), got %1").arg(sampledBright)));
    // Wait for ColorRange overlay refresh and confirm non-zero weight on the exact sampled blue patch
    QVERIFY(ctrl.worker().waitForIdle(10000));
    QCoreApplication::processEvents();
    const QImage colorOv = lt->maskOverlayImage();
    QVERIFY(!colorOv.isNull());
    const QColor sampledBlueOv = colorOv.pixelColor(colorOv.width() / 4, colorOv.height() / 2);
    QVERIFY2(sampledBlueOv.alpha() > 40,
             qPrintable(QStringLiteral("Expected non-zero ColorRange mask weight at sampled blue pixel, got alpha=%1")
                            .arg(sampledBlueOv.alpha())));

    // 4. Spot Heal circle over white blemish at (0.75, 0.50)
    lt->setActiveTool(rawlab::LocalToolsController::ToolSpotHeal);
    lt->setSpotRadius(0.04);
    const int si = lt->addSpotCircle(0.75, 0.50);
    QCOMPARE(si, 0);
    QVERIFY(ctrl.worker().waitForIdle(10000));
    QCoreApplication::processEvents();
    const double healedBlemishLuma = patchMeanLuma(ctrl.latestFrame()->image, 0.75, 0.50, 2);
    QVERIFY2(healedBlemishLuma < baseBlemishLuma - 40.0,
             qPrintable(QStringLiteral("Expected blemish healed: before=%1 after=%2").arg(baseBlemishLuma).arg(healedBlemishLuma)));

    // 5. Undo removes spot heal cleanly; Redo restores it
    QVERIFY(ctrl.canUndo());
    ctrl.undo();
    QCOMPARE(lt->spotCount(), 0);
    QVERIFY(ctrl.canRedo());
    ctrl.redo();
    QCOMPARE(lt->spotCount(), 1);
}

void LocalMasksSpotHealTests::testQmlMainShortcutsOverlayDragsUngrabAndL10n() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString pngPath = createSyntheticTestPng(tmp.filePath(QStringLiteral("qml_test.png")));

    QQmlApplicationEngine engine;
    QList<QQmlError> qmlWarnings;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine,
                     [&](const QList<QQmlError>& errs) { qmlWarnings.append(errs); });
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
    QVERIFY2(!engine.rootObjects().isEmpty(), "Failed to load Main.qml");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    QVERIFY(window != nullptr);
    auto* ctrl = window->property("controller").value<rawlab::DevelopController*>();
    QVERIFY(ctrl != nullptr);
    ctrl->setDataDir(tmp.filePath(QStringLiteral("qml_data")));
    ctrl->setAutoSaveTimerEnabled(false);
    ctrl->openFile(pngPath);
    QVERIFY(ctrl->worker().waitForIdle(10000));
    QCoreApplication::processEvents();

    auto* lt = ctrl->localTools();
    auto* overlay = window->findChild<rawlab::LocalToolsOverlayItem*>(QStringLiteral("localToolsOverlayItem"));
    QVERIFY(overlay != nullptr);

    // Tool exclusivity: Crop <-> Masks <-> Heal
    ctrl->setCropToolActive(true);
    QVERIFY(ctrl->cropToolActive());
    lt->toggleMasksTool();
    QVERIFY(!ctrl->cropToolActive());
    QVERIFY(lt->localMasksToolActive());
    const double initBrushR = lt->brushRadius();
    lt->stepActiveToolRadius(true);
    QVERIFY(lt->brushRadius() > initBrushR);
    lt->toggleMaskOverlay();
    QVERIFY(!lt->showMaskOverlay());
    lt->toggleMaskOverlay();
    QVERIFY(lt->showMaskOverlay());

    // Multi-tick QMouseEvent drags on LocalToolsOverlayItem (Radial + Brush + Ungrab + Spot Heal)
    overlay->setImageBounds(QRectF(100.0, 100.0, 600.0, 400.0));
    lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::RadialGradient));
    const QPointF centerPt(400.0, 300.0);
    const QPointF shiftedPt(460.0, 340.0);
    QMouseEvent pressRad(QEvent::MouseButtonPress, centerPt, centerPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent moveRad(QEvent::MouseMove, shiftedPt, shiftedPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent relRad(QEvent::MouseButtonRelease, shiftedPt, shiftedPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(overlay, &pressRad);
    QCoreApplication::sendEvent(overlay, &moveRad);
    QCoreApplication::sendEvent(overlay, &relRad);
    const double movedCx = lt->selectedComponent().value(QStringLiteral("radial")).toMap()
                               .value(QStringLiteral("center")).toMap().value(QStringLiteral("x")).toDouble();
    QVERIFY(movedCx > 0.55);

    // Brush stroke + mid-drag ungrabMouse() finalization
    lt->addComponentToSelectedLayer(static_cast<int>(rawlab::MaskComponentKind::Brush), 0);
    QMouseEvent pressBr(QEvent::MouseButtonPress, QPointF(220, 220), QPointF(220, 220), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent moveBr(QEvent::MouseMove, QPointF(280, 250), QPointF(280, 250), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(overlay, &pressBr);
    QCoreApplication::sendEvent(overlay, &moveBr);
    overlay->ungrabMouse();
    QCOMPARE(lt->selectedComponent().value(QStringLiteral("brush")).toMap().value(QStringLiteral("strokeCount")).toInt(), 1);

    // Spot Heal: click -> circle, drag -> stroke, Alt+click -> manual source
    lt->toggleSpotHealTool();
    QVERIFY(lt->spotHealToolActive());
    QMouseEvent pSpot(QEvent::MouseButtonPress, QPointF(300, 250), QPointF(300, 250), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent rSpot(QEvent::MouseButtonRelease, QPointF(301, 251), QPointF(301, 251), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(overlay, &pSpot);
    QCoreApplication::sendEvent(overlay, &rSpot);
    QCOMPARE(lt->spotCount(), 1);
    QCOMPARE(lt->selectedSpot().value(QStringLiteral("shape")).toInt(), 0);

    QMouseEvent pAlt(QEvent::MouseButtonPress, QPointF(420, 250), QPointF(420, 250), Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
    QCoreApplication::sendEvent(overlay, &pAlt);
    QCOMPARE(lt->selectedSpot().value(QStringLiteral("sourceMode")).toInt(), 1);

    QVERIFY(lt->handleEscape());
    QCOMPARE(lt->activeTool(), static_cast<int>(rawlab::LocalToolsController::ToolNone));

    // Zero QML runtime warnings
    for (const auto& w : qmlWarnings) {
        qWarning() << "QML warning:" << w.toString();
    }
    QCOMPARE(qmlWarnings.size(), 0);

    // 6-locale L10n audit via QLocale::setDefault across all 6 locales (zh_CN, en_US, de_DE, fr_FR, ja_JP, es_ES)
    const QStringList keysToAudit = {
        QStringLiteral("局部蒙版"), QStringLiteral("污点修复"), QStringLiteral("蒙版叠加"),
        QStringLiteral("新建蒙版"), QStringLiteral("线性渐变"), QStringLiteral("径向渐变"),
        QStringLiteral("笔刷"), QStringLiteral("亮度范围"), QStringLiteral("色彩范围"),
        QStringLiteral("低饱和保护"), QStringLiteral("画布吸管采样"), QStringLiteral("局部曲线"),
        QStringLiteral("反选蒙版"), QStringLiteral("复制图层"), QStringLiteral("复制并反转"),
        QStringLiteral("选择背景"), QStringLiteral("只看这一层"),
        QStringLiteral("显示全部"), QStringLiteral("更多图层操作"), QStringLiteral("只显示“{0}”这一层的效果"),
        QStringLiteral("自动采样源"),
        QStringLiteral("手动采样源"), QStringLiteral("圆点"), QStringLiteral("路径"),
        QStringLiteral("控制点"), QStringLiteral("自动边缘蒙版"), QStringLiteral("清空"),
        QStringLiteral("色相容差"), QStringLiteral("饱和度容差"), QStringLiteral("明度容差"),
        QStringLiteral("反选"), QStringLiteral("副本")
    };
    const QLocale prevLocale;
    QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
    for (const QString& key : keysToAudit) {
        QCOMPARE(ctrl->trKey(key), key);
    }
    const QList<QString> nonZhLocales = {
        QStringLiteral("en_US"), QStringLiteral("de_DE"), QStringLiteral("fr_FR"),
        QStringLiteral("ja_JP"), QStringLiteral("es_ES")
    };
    for (const QString& loc : nonZhLocales) {
        QLocale::setDefault(QLocale(loc));
        for (const QString& key : keysToAudit) {
            const QString translated = ctrl->trKey(key);
            QVERIFY2(!translated.isEmpty() && translated != key,
                     qPrintable(QStringLiteral("Untranslated key '%1' in locale %2 -> '%3'")
                                    .arg(key, loc, translated)));
        }
    }
    QLocale::setDefault(prevLocale);
}

void LocalMasksSpotHealTests::testV2InterrogateRegressions() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString pngA = createSyntheticTestPng(tmp.filePath(QStringLiteral("a.png")));
    const QString pngB = createSyntheticTestPng(tmp.filePath(QStringLiteral("b.png")));

    QQmlApplicationEngine engine;
    QList<QQmlError> qmlWarnings;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine,
                     [&](const QList<QQmlError>& errs) { qmlWarnings.append(errs); });
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
    QVERIFY(!engine.rootObjects().isEmpty());
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    QVERIFY(window != nullptr);
    auto* ctrl = window->property("controller").value<rawlab::DevelopController*>();
    QVERIFY(ctrl != nullptr);
    ctrl->setDataDir(tmp.filePath(QStringLiteral("reg_data")));
    ctrl->setAutoSaveTimerEnabled(false);
    ctrl->openFile(pngA);
    QVERIFY(ctrl->worker().waitForIdle(10000));
    QCoreApplication::processEvents();

    auto* lt = ctrl->localTools();
    auto* overlay = window->findChild<rawlab::LocalToolsOverlayItem*>(QStringLiteral("localToolsOverlayItem"));
    auto* inspectorDock = window->findChild<QQuickItem*>(QStringLiteral("inspectorDock"));
    QVERIFY(overlay != nullptr);
    QVERIFY(inspectorDock != nullptr);
    overlay->setImageBounds(QRectF(100.0, 100.0, 600.0, 400.0));

    // 1. resetLayerAdjustments resets identity custom local tone curve
    inspectorDock->setProperty("activeGroup", QStringLiteral("masks"));
    QCoreApplication::processEvents();
    QVERIFY(lt->localMasksToolActive());
    QCOMPARE(lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::RadialGradient)), 0);
    lt->setLocalToneCurveCustom(0, true);
    QVERIFY(lt->selectedLayer().value(QStringLiteral("adjustments")).toMap().value(QStringLiteral("toneCurveCustom")).toBool());
    lt->resetLayerAdjustments(0);
    QVERIFY(!lt->selectedLayer().value(QStringLiteral("adjustments")).toMap().value(QStringLiteral("toneCurveCustom")).toBool());

    // 2. Local Tone Curve starts as an always-visible square identity line; double-click removes interior points without moving white endpoint (1, 1) and collapses back to default straight line when 2 identity endpoints remain
    QVERIFY(window->findChild<QQuickItem*>(QStringLiteral("localCurveSwitch")) == nullptr);
    auto* curveCanvas = window->findChild<QQuickItem*>(QStringLiteral("localToneCurveCanvas"));
    QVERIFY(curveCanvas != nullptr);
    QCoreApplication::processEvents();
    QVERIFY2(curveCanvas->width() > 60.0 && std::abs(curveCanvas->width() - curveCanvas->height()) < 1.5,
             qPrintable(QStringLiteral("localToneCurveCanvas size=%1x%2").arg(curveCanvas->width()).arg(curveCanvas->height())));
    QVERIFY(!lt->selectedLayer().value(QStringLiteral("adjustments")).toMap().value(QStringLiteral("toneCurveCustom")).toBool());

    lt->setLocalToneCurveCustom(0, true);
    QVERIFY(lt->insertLocalToneCurvePoint(0, 0.25, 0.30, false) == 1);
    QVERIFY(lt->insertLocalToneCurvePoint(0, 0.50, 0.70, false) == 2);
    QCoreApplication::processEvents();
    const double pad = 14.0;
    auto sendDblClick = [&](double nx, double ny) {
        const QPointF px(pad + nx * (curveCanvas->width() - 2.0 * pad) + 2.0,
                         pad + (1.0 - ny) * (curveCanvas->height() - 2.0 * pad) - 2.0);
        QMouseEvent p1(QEvent::MouseButtonPress, px, px, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent r1(QEvent::MouseButtonRelease, px, px, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QMouseEvent p2(QEvent::MouseButtonPress, px, px, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent dbl(QEvent::MouseButtonDblClick, px, px, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent r2(QEvent::MouseButtonRelease, px, px, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(curveCanvas, &p1);
        QCoreApplication::sendEvent(curveCanvas, &r1);
        QCoreApplication::sendEvent(curveCanvas, &p2);
        QCoreApplication::sendEvent(curveCanvas, &dbl);
        QCoreApplication::sendEvent(curveCanvas, &r2);
    };
    sendDblClick(0.50, 0.70);
    const QVariantList ptsAfterFirst = lt->selectedLayer().value(QStringLiteral("adjustments")).toMap()
                                           .value(QStringLiteral("toneCurvePoints")).toList();
    QCOMPARE(ptsAfterFirst.size(), 3);
    QVERIFY(std::abs(ptsAfterFirst.last().toMap().value(QStringLiteral("x")).toDouble() - 1.0) < 1e-4);
    QVERIFY(std::abs(ptsAfterFirst.last().toMap().value(QStringLiteral("y")).toDouble() - 1.0) < 1e-4);

    sendDblClick(0.25, 0.30);
    QVERIFY(!lt->selectedLayer().value(QStringLiteral("adjustments")).toMap().value(QStringLiteral("toneCurveCustom")).toBool());
    const QVariantList polyAfter = lt->sampleLocalToneCurvePolyline(0, 33);
    QCOMPARE(polyAfter.size(), 33);
    QVERIFY(std::abs(polyAfter.first().toMap().value(QStringLiteral("x")).toDouble() - 0.0) < 1e-6);
    QVERIFY(std::abs(polyAfter.first().toMap().value(QStringLiteral("y")).toDouble() - 0.0) < 1e-6);
    QVERIFY(std::abs(polyAfter.last().toMap().value(QStringLiteral("x")).toDouble() - 1.0) < 1e-6);
    QVERIFY(std::abs(polyAfter.last().toMap().value(QStringLiteral("y")).toDouble() - 1.0) < 1e-6);

    // 3. Interrupted Radial drag via space-pan closes history gesture cleanly (next drag is a separate undo step)
    const int undoBeforeDrag = ctrl->undoCount();
    const QPointF radCenter(400.0, 300.0);
    const QPointF radMove1(440.0, 300.0);
    QMouseEvent rp1(QEvent::MouseButtonPress, radCenter, radCenter, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent rm1(QEvent::MouseMove, radMove1, radMove1, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(overlay, &rp1);
    QCoreApplication::sendEvent(overlay, &rm1);
    overlay->setSpacePanActive(true);
    overlay->setSpacePanActive(false);
    QCOMPARE(ctrl->undoCount(), undoBeforeDrag + 1);
    lt->setRadialParams(0, 0, 0.62, 0.50, 0.25, 0.25, 0.0, 50.0, 50.0, false);
    QCOMPARE(ctrl->undoCount(), undoBeforeDrag + 2);

    // 4. Mid-stroke setActiveTool(ToolNone) finalizes brush gesture cleanly
    lt->addComponentToSelectedLayer(static_cast<int>(rawlab::MaskComponentKind::Brush), 0);
    const int undoBeforeBrush = ctrl->undoCount();
    lt->beginBrushStroke(0.3, 0.3);
    lt->appendBrushPoint(0.4, 0.4);
    lt->setActiveTool(rawlab::LocalToolsController::ToolNone);
    QCOMPARE(ctrl->undoCount(), undoBeforeBrush + 1);
    lt->setActiveTool(rawlab::LocalToolsController::ToolLocalMasks);
    lt->beginBrushStroke(0.5, 0.5);
    lt->endBrushStroke();
    QCOMPARE(ctrl->undoCount(), undoBeforeBrush + 2);

    // 5. Photo switch while InspectorDock activeGroup == "masks" re-arms ToolLocalMasks
    inspectorDock->setProperty("activeGroup", QStringLiteral("masks"));
    ctrl->openFile(pngB);
    QVERIFY(ctrl->worker().waitForIdle(10000));
    QCoreApplication::processEvents();
    QVERIFY(lt->localMasksToolActive());
    QCOMPARE(qmlWarnings.size(), 0);
}

void LocalMasksSpotHealTests::testRasterMaskWireFormatAndSchema() {
    // zlib(00 40 80 ff 10 20)，3x2。
    const QJsonObject raster = rasterObject(3, 2, QStringLiteral("eJxjcGj4L6AAAAaDAfA="));
    const QJsonObject wire = rasterMasks(raster);
    rawlab::SdrDevelopParams p{};
    p.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
    p.localMasks = rawlab::LocalMaskStackState::fromJson(wire);
    QCOMPARE(p.localMasks.toJson(), wire);
    QJsonObject anonymous = raster;
    anonymous.remove(QStringLiteral("source"));
    QCOMPARE(firstRaster(rawlab::LocalMaskStackState::fromJson(rasterMasks(anonymous)).toJson()), anonymous);
    QVERIFY(p.localMasks != rawlab::LocalMaskStackState::fromJson(
        rasterMasks(rasterObject(3, 2, QStringLiteral("eJxjcGj4L6AAAAaDAfB=")))));
    const QJsonArray area{0.1, 1.0 / 3, 0.123456789012345, 1};
    const auto part = rawlab::LocalMaskStackState::fromJson(rasterMasks(withRasterField(raster, "rect", area)));
    QVERIFY(part.rastersValid() && part != p.localMasks);
    QCOMPARE(firstRaster(part.toJson()).value(QStringLiteral("rect")).toArray(), area);

    rawlab::SdrDevelopParams plain{};
    plain.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
    plain.localMasks = buildRichLocalMaskStack();
    rawlab::CatalogRepository catalog;
    for (bool isRaster : {false, true}) {
        const auto schemaOf = [&](const rawlab::SdrDevelopParams& params, auto build) {
            rawlab::DarkroomState st{};
            st.params = params;
            st.params.rasterInput = isRaster;
            const std::string json = build(st, catalog, isRaster, QStringLiteral("/tmp/photo"), nullptr);
            const QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(json)).object();
            const QJsonObject masks = root.value(QStringLiteral("edits")).toObject().value(QStringLiteral("local_masks")).toObject();
            return std::make_pair(root.value(QStringLiteral("schema_version")).toInt(), masks);
        };
        QCOMPARE(schemaOf(p, rawlab::buildCanonicalEditStateJson), std::make_pair(28, wire));
        QCOMPARE(schemaOf(p, rawlab::buildSessionEditStateJson), std::make_pair(28, wire));
        QCOMPARE(schemaOf(plain, rawlab::buildCanonicalEditStateJson).first, 22);
    }

    // 手写的 RFB1 组件字节：kind 6、宽、高、羽化、盖住的范围、source、data。
    QJsonObject layer = rasterMasks(withRasterField(rasterObject(1536, 1024, QStringLiteral("AQ+/Zg==")), "source", QStringLiteral("s/1")))
                            .value(QStringLiteral("layers")).toArray().at(0).toObject();
    QJsonObject component = layer.value(QStringLiteral("components")).toArray().at(0).toObject();
    component.insert(QStringLiteral("op"), QStringLiteral("intersect"));
    component.insert(QStringLiteral("inverted"), true);
    component.insert(QStringLiteral("opacity"), 50.0);
    component.insert(QStringLiteral("raster"), withRasterField(component.value(QStringLiteral("raster")).toObject(), "feather", 12.5));
    layer.insert(QStringLiteral("id"), QStringLiteral("m"));
    layer.insert(QStringLiteral("name"), QStringLiteral("S"));
    layer.insert(QStringLiteral("components"), QJsonArray{component});
    layer.insert(QStringLiteral("adjustments"), QJsonObject{});
    rawlab::SdrDevelopParams exact{};
    exact.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonObject{{QStringLiteral("layers"), QJsonArray{layer}}});
    const std::vector<uint8_t> frame = rawlab::encodeFullSnapshot(exact);
    QByteArray bytes = QByteArray("0100000001000000" "010000006d" "0100000053" "01" "0000c842" "01000000"
                                  "020000006331" "06000000" "02000000" "03" "00004842" "00060000" "00040000" "00004841"
                                  "00000000" "00000000" "0000803f" "0000803f"
                                  "03000000732f31" "0800000041512b2f5a673d3d") + QByteArray(17 * 8, '0');
    QCOMPARE(rfb1Record(frame, 0x0A00).toHex(), bytes);
    component.insert(QStringLiteral("raster"), withRasterField(component.value(QStringLiteral("raster")).toObject(), "rect",
                                                               QJsonArray{0.25, 0.5, 0.75, 1}));
    layer.insert(QStringLiteral("components"), QJsonArray{component});
    rawlab::SdrDevelopParams partial{};
    partial.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonObject{{QStringLiteral("layers"), QJsonArray{layer}}});
    bytes.replace(116, 32, "0000803e" "0000003f" "0000403f" "0000803f");
    QCOMPARE(rfb1Record(rawlab::encodeFullSnapshot(partial), 0x0A00).toHex(), bytes);
    QCOMPARE(rfb1Record(frame, 0x0001).toHex(), QByteArray("1c000000"));

    // 拖动别的滑块时，增量帧里不带蒙版数据。
    rawlab::SdrDevelopParams dragged = exact;
    dragged.exposureEv = 0.5f;
    QVERIFY(rfb1Record(rawlab::encodeIncrementalPatch(exact, dragged), 0x0A00).isEmpty());

    // 同一个会话里先升到 28，再随蒙版删除退回；核心会拒绝版本低于 28 的栅格帧。
    sony2fuji_session* session = nullptr;
    QCOMPARE(sony2fuji_session_create(&session), SONY2FUJI_STATUS_OK);
    rawlab::SessionCommitTracker tracker;
    QCOMPARE(tracker.commit(session, plain), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.commit(session, p), SONY2FUJI_STATUS_OK);
    p.localMasks.layers[0].components[0].opacity = 40.0f;
    QCOMPARE(tracker.commit(session, p), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.commit(session, plain), SONY2FUJI_STATUS_OK);
    QCOMPARE(tracker.incrementalPatchCount(), 3ull);
    sony2fuji_session_destroy(session);
    QCOMPARE(rfb1Record(rawlab::encodeFullSnapshot(plain), 0x0001).toHex(), QByteArray("16000000"));
}

void LocalMasksSpotHealTests::testRasterMaskFromCoreCliSurvivesStoreRoundTrips() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    const QString photo = createSyntheticTestPng(tmp.filePath(QStringLiteral("a.png")));
    const QJsonObject raster = rampRaster();
    QString err;
    QVERIFY2(writeEditWithCoreCli(tmp, dataDir, photo, true, rasterMasks(raster), err), qPrintable(err));
    QCOMPARE(storedSettings(dataDir, photo).value(QStringLiteral("schemaVersion")).toInt(), 28);

    // 客户端不认识的字段与蒙版一起保留。
    {
        StoreHandle store(dataDir);
        QJsonObject record = store.record(photo);
        QJsonObject state = record.value(QStringLiteral("state")).toObject();
        QJsonObject settings = state.value(QStringLiteral("settings")).toObject();
        settings.insert(QStringLiteral("futureSetting"), QJsonObject{{QStringLiteral("a"), 1}});
        state.insert(QStringLiteral("settings"), settings);
        record.insert(QStringLiteral("state"), state);
        QVERIFY(store.write(photo, record));
    }

    rawlab::CatalogRepository catalog;
    rawlab::EditStoreBridge store;
    store.setDataDir(dataDir);
    rawlab::DarkroomState st{};
    QVERIFY2(store.loadPhotoEdit(photo, catalog, st, &err, true), qPrintable(err));
    QCOMPARE(firstRaster(st.params.localMasks.toJson()), raster);

    st.params.exposureEv = 0.5f;
    QVERIFY2(store.savePhotoEdit(photo, st, true, &err), qPrintable(err));
    QJsonObject settings = storedSettings(dataDir, photo);
    QCOMPARE(firstRaster(settings.value(QStringLiteral("localMasks")).toObject()), raster);
    QCOMPARE(settings.value(QStringLiteral("schemaVersion")).toInt(), 28);
    QCOMPARE(settings.value(QStringLiteral("futureSetting")).toObject().value(QStringLiteral("a")).toInt(), 1);

    // 代理接管前的快照恢复后也带着同一张蒙版。
    rawlab::EditSnapshotSummary snapshot;
    QVERIFY2(store.ensurePreAgentBaselineSnapshot(photo, st, true, QStringLiteral("Before"), snapshot, &err), qPrintable(err));
    rawlab::DarkroomState restored{};
    QVERIFY2(store.loadSnapshotState(photo, snapshot.snapshotId, catalog, restored, &err), qPrintable(err));
    QCOMPARE(firstRaster(restored.params.localMasks.toJson()), raster);

    // 换成别的蒙版：版本退回，与核心的规则一致；换回来再升到 28。
    const rawlab::LocalMaskStackState withRaster = st.params.localMasks;
    QVERIFY(store.loadPhotoEdit(photo, catalog, st, &err, true));
    st.params.localMasks = buildRichLocalMaskStack();
    QVERIFY2(store.savePhotoEdit(photo, st, true, &err), qPrintable(err));
    QCOMPARE(storedSettings(dataDir, photo).value(QStringLiteral("schemaVersion")).toInt(), 27);
    QVERIFY(store.loadPhotoEdit(photo, catalog, st, &err, true));
    st.params.localMasks = withRaster;
    QVERIFY2(store.savePhotoEdit(photo, st, true, &err), qPrintable(err));
    settings = storedSettings(dataDir, photo);
    QCOMPARE(settings.value(QStringLiteral("schemaVersion")).toInt(), 28);
    QCOMPARE(firstRaster(settings.value(QStringLiteral("localMasks")).toObject()), raster);

    // 只剩图像蒙版的照片，删掉蒙版后不留下空记录；中途换过蒙版（版本 27）也一样。
    const QString other = createSyntheticTestPng(tmp.filePath(QStringLiteral("b.png")));
    for (const bool viaOtherMask : {false, true}) {
        QVERIFY2(writeEditWithCoreCli(tmp, dataDir, other, true, rasterMasks(raster), err, static_cast<int>(rawlab::kDefaultProcessingVersion)), qPrintable(err));
        QVERIFY(store.loadPhotoEdit(other, catalog, st, &err, true));
        if (viaOtherMask) {
            st.params.localMasks = buildRichLocalMaskStack();
            QVERIFY(store.savePhotoEdit(other, st, true, &err));
            QVERIFY(store.loadPhotoEdit(other, catalog, st, &err, true));
        }
        st.params.localMasks.layers.clear();
        QVERIFY2(store.savePhotoEdit(other, st, true, &err), qPrintable(err));
        QVERIFY(!store.loadPhotoEdit(other, catalog, st, &err, true));
    }

    // 用旧版本调过的照片清空后仍留着版本，否则会悄悄换成新照片的默认版本。
    QVERIFY2(writeEditWithCoreCli(tmp, dataDir, other, true, rasterMasks(raster), err), qPrintable(err));
    QVERIFY(store.loadPhotoEdit(other, catalog, st, &err, true));
    st.params.localMasks.layers.clear();
    QVERIFY2(store.savePhotoEdit(other, st, true, &err), qPrintable(err));
    QVERIFY(store.loadPhotoEdit(other, catalog, st, &err, true));
    QCOMPARE(st.params.processingVersion, 4u);
}

void LocalMasksSpotHealTests::testRasterMaskPixelsMatchCore() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    const QString rawPhoto = tmp.filePath(QStringLiteral("raw.dng"));
    QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), rawPhoto));
    const QString pngPhoto = createSyntheticTestPng(tmp.filePath(QStringLiteral("a.png")));

    for (const bool isRaster : {false, true}) {
        const QString photo = isRaster ? pngPhoto : rawPhoto;
        // 一张蒙版盖住整张照片，另一张只盖住右边一块，左上各有一截没存。
        const QJsonObject masks = rasterMasks(isRaster ? withRasterField(rampRaster(), "rect", QJsonArray{0.25, 0.125, 1, 1}) : rampRaster());
        QString err;
        QVERIFY2(writeEditWithCoreCli(tmp, dataDir, photo, isRaster, masks, err), qPrintable(err));
        const QImage plain = exportWithCoreCli(tmp, handWrittenRecipe(photo, isRaster, {}), err);
        const QImage expected = exportWithCoreCli(tmp, handWrittenRecipe(photo, isRaster, masks), err);
        QVERIFY2(!plain.isNull() && !expected.isNull(), qPrintable(err));
        QVERIFY(imageDiff(plain, expected).max > 20);
        QCOMPARE(expected.pixelColor(2, expected.height() / 2), plain.pixelColor(2, plain.height() / 2));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.setPreviewLongEdge(0);
        const auto frame = [&] {
            const bool idle = ctrl.worker().waitForIdle(60000);
            QCoreApplication::processEvents();
            return idle && ctrl.latestFrame() ? ctrl.latestFrame()->image : QImage();
        };
        ctrl.openFile(photo);
        const ImageDiff shown = imageDiff(frame(), expected);
        QVERIFY2(shown.max <= 2 && shown.mean <= 0.5,
                 qPrintable(QStringLiteral("raster=%1 max=%2 mean=%3").arg(isRaster).arg(shown.max).arg(shown.mean)));

        ctrl.localTools()->setActiveTool(rawlab::LocalToolsController::ToolLocalMasks);
        QVERIFY(ctrl.worker().waitForIdle(60000));
        QCoreApplication::processEvents();
        const QImage overlay = ctrl.localTools()->maskOverlayImage();
        QVERIFY(!overlay.isNull());
        QCOMPARE(overlay.pixelColor(overlay.width() / 8, overlay.height() / 2).alpha(), 0);
        QVERIFY(overlay.pixelColor(overlay.width() * 7 / 8, overlay.height() / 2).alpha() > 40);

        // 光学扩散这类外观整份提交 JSON，不走二进制帧。
        ctrl.updateAnalogOpticalDiffusion({{QStringLiteral("enabled"), true}, {QStringLiteral("intensity"), 1.25}}, false);
        ctrl.setExposureEv(0.5, false);
        QVERIFY(ctrl.darkroomState().requiresJsonCommit());
        const QImage viaJson = frame();
        QJsonObject recipe = handWrittenRecipe(photo, isRaster, masks, 0.5);
        QJsonObject edits = recipe.value(QStringLiteral("edits")).toObject();
        edits.insert(QStringLiteral("optical_diffusion"), ctrl.darkroomState().opticalDiffusion.toJson(false));
        recipe.insert(QStringLiteral("edits"), edits);
        const QImage expectedJson = exportWithCoreCli(tmp, recipe, err);
        QVERIFY2(!expectedJson.isNull(), qPrintable(err));
        QVERIFY(imageDiff(expectedJson, expected).max > 5);
        const ImageDiff json = imageDiff(viaJson, expectedJson);
        QVERIFY2(json.max <= 2 && json.mean <= 0.5,
                 qPrintable(QStringLiteral("json raster=%1 max=%2 mean=%3").arg(isRaster).arg(json.max).arg(json.mean)));

        const QString exported = tmp.filePath(QStringLiteral("app%1.jpg").arg(isRaster));
        QSignalSpy exportSpy(&ctrl, &rawlab::DevelopController::exportFinished);
        ctrl.startExport(exported, 0, static_cast<int>(SONY2FUJI_EXPORT_COLOR_SRGB), 100,
                         static_cast<int>(SONY2FUJI_TIFF_COMPRESSION_DEFLATE), 0,
                         static_cast<int>(SONY2FUJI_OUTPUT_SHARPENING_OFF), false, false);
        QVERIFY(exportSpy.wait(60000));
        QVERIFY2(exportSpy.first().at(0).toBool(), qPrintable(exportSpy.first().at(2).toString()));
        const ImageDiff out = imageDiff(QImage(exported), exportWithCoreCli(tmp, recipe, err, true));
        QVERIFY2(out.max <= 2 && out.mean <= 0.5,
                 qPrintable(QStringLiteral("export raster=%1 max=%2 mean=%3").arg(isRaster).arg(out.max).arg(out.mean)));
    }
}

void LocalMasksSpotHealTests::testRasterMaskEditsUndoCopyPasteAndBudget() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    const QString photoA = createSyntheticTestPng(tmp.filePath(QStringLiteral("a.png")));
    const QString photoB = createSyntheticTestPng(tmp.filePath(QStringLiteral("b.png")));
    // 两张 2048x2048 正好用满整叠的像素上限。
    const QJsonObject raster = rasterObject(2048, 2048, encodeRampMask(2048, 2048));
    QString err;
    QVERIFY2(writeEditWithCoreCli(tmp, dataDir, photoA, true, rasterMasks(raster), err), qPrintable(err));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(dataDir);
    ctrl.setAutoSaveTimerEnabled(false);
    const auto open = [&](const QString& photo) {
        ctrl.openFile(photo);
        QVERIFY(ctrl.worker().waitForIdle(30000));
        QCoreApplication::processEvents();
    };
    const auto masks = [&] { return ctrl.darkroomState().params.localMasks.toJson(); };
    open(photoA);
    auto* lt = ctrl.localTools();
    QCOMPARE(lt->layerCount(), 1);
    const QJsonObject before = masks();

    lt->setComponentOp(0, 0, 1);
    lt->setComponentInverted(0, 0, true);
    lt->setComponentOpacity(0, 0, 40.0, false);
    lt->setComponentEnabled(0, 0, false);
    const QJsonObject edited = firstComponent(masks());
    QCOMPARE(edited.value(QStringLiteral("op")).toString(), QStringLiteral("subtract"));
    QCOMPARE(edited.value(QStringLiteral("inverted")).toBool(), true);
    QCOMPARE(edited.value(QStringLiteral("opacity")).toDouble(), 40.0);
    QCOMPARE(edited.value(QStringLiteral("enabled")).toBool(), false);
    QCOMPARE(edited.value(QStringLiteral("raster")).toObject(), raster);
    const QJsonObject afterEdits = masks();
    for (int i = 0; i < 4; ++i) ctrl.undo();
    QCOMPARE(masks(), before);
    for (int i = 0; i < 4; ++i) ctrl.redo();
    QCOMPARE(masks(), afterEdits);

    // 第三张会超出上限：不能产生核心拒绝的编辑，也不留下撤销步骤。
    QCOMPARE(lt->duplicateSelectedLayer(), 1);
    const int undoCount = ctrl.undoCount();
    QCOMPARE(lt->duplicateSelectedLayer(), -1);
    QCOMPARE(lt->layerCount(), 2);
    QCOMPARE(ctrl.undoCount(), undoCount);
    ctrl.undo();
    QCOMPARE(masks(), afterEdits);

    QVERIFY2(ctrl.workflow()->copyCurrentAdjustments(ctrl.workflow()->allModulesScope()),
             qPrintable(ctrl.workflow()->transferStatusMessage()));
    open(photoB);
    QCOMPARE(lt->layerCount(), 0);
    QVERIFY2(ctrl.workflow()->pasteToCurrentPhoto(), qPrintable(ctrl.workflow()->transferStatusMessage()));
    QCOMPARE(masks(), afterEdits);
    QVERIFY(ctrl.flushPendingSave());
    const QJsonObject pasted = storedSettings(dataDir, photoB);
    QCOMPARE(firstRaster(pasted.value(QStringLiteral("localMasks")).toObject()), raster);
    QCOMPARE(pasted.value(QStringLiteral("schemaVersion")).toInt(), 28);
    ctrl.undo();
    QCOMPARE(lt->layerCount(), 0);
    ctrl.redo();
    QCOMPARE(masks(), afterEdits);

    lt->removeComponent(0, 0);
    QVERIFY(!QJsonDocument(masks()).toJson().contains("raster"));
    ctrl.undo();
    QCOMPARE(masks(), afterEdits);
    lt->removeLayer(0);
    QCOMPARE(lt->layerCount(), 0);
}

void LocalMasksSpotHealTests::testDamagedRasterMaskIsRejectedOrKeptVerbatim() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QJsonObject good = rasterObject(2, 2, QStringLiteral("eNpj+N/gAAAEQQHA"));
    const QJsonObject flippedByte = withRasterField(good, "data", QStringLiteral("eNpj+N/gAAAEQQHB"));
    const std::vector<QJsonObject> badFields = {
        withRasterField(good, "encoding", QStringLiteral("raw")), withRasterField(good, "future", 1),
        withRasterField(good, "feather", 100.5), withRasterField(good, "feather", QStringLiteral("10")),
        withRasterField(good, "rect", QJsonValue::Null), withRasterField(good, "rect", QJsonArray{0, 0, 1}),
        withRasterField(good, "rect", QJsonArray{QStringLiteral("0"), 0, 1, 1}), withRasterField(good, "rect", QJsonArray{0.5, 0, 0.5, 1}),
        withRasterField(good, "rect", QJsonArray{0, 0.6, 1, 0.4}), withRasterField(good, "rect", QJsonArray{-0.1, 0, 1, 1}),
        withRasterField(good, "rect", QJsonArray{0, 0, 1, 1.5}), withRasterField(good, "rect", QJsonArray{0, 0, 1e-6, 1}),
        withRasterField(good, "width", 1.5), withRasterField(good, "width", QStringLiteral("2")),
        withRasterField(good, "width", 0), withRasterField(good, "height", 2049),
        withRasterField(good, "data", QJsonValue::Null), withRasterField(good, "data", QStringLiteral("")),
        withRasterField(good, "data", QStringLiteral("not base64!!")), withRasterField(good, "data", QStringLiteral("AAA")),
        withRasterField(good, "data", QStringLiteral("A===")), withRasterField(good, "data", QString(262148, u'A')),
        withRasterField(good, "source", QJsonValue::Null), withRasterField(good, "source", QString(65, u's')),
        withRasterField(good, "source", QStringLiteral("主体")), QJsonObject{}
    };
    for (const QJsonObject& bad : badFields) {
        QVERIFY2(!rawlab::LocalMaskStackState::fromJson(rasterMasks(bad)).rastersValid(), QJsonDocument(bad).toJson().constData());
    }
    rawlab::CatalogRepository catalog;
    QString err;

    // 复制、预设和同步用的传输内容：核心会解码核对，失败时目标照片不变。
    rawlab::DarkroomState source{};
    source.params.rasterInput = true;
    source.params.localMasks = rawlab::LocalMaskStackState::fromJson(rasterMasks(good));
    QJsonObject payload;
    const QString photoPath = createSyntheticTestPng(tmp.filePath(QStringLiteral("src.png")));
    QVERIFY2(rawlab::AdjustmentTransferBridge::captureTransferPayload(
                 source, catalog, true, photoPath, rawlab::TransferModuleScope::allSelected(), payload, &err), qPrintable(err));
    QCOMPARE(firstRaster(payload.value(QStringLiteral("local_masks")).toObject()), good);
    std::vector<QJsonObject> damaged = badFields;
    damaged.push_back(flippedByte);
    damaged.push_back(withRasterField(good, "width", 3));
    for (const QJsonObject& bad : damaged) {
        QJsonObject broken = payload;
        broken.insert(QStringLiteral("local_masks"), rasterMasks(bad));
        QVERIFY(!rawlab::AdjustmentTransferBridge::validateTransferPayload(broken, nullptr, &err));
        rawlab::DarkroomState out{};
        bool changed = true;
        QVERIFY(!rawlab::AdjustmentTransferBridge::prepareAndApplyTransfer(
            broken, source, catalog, true, false, photoPath, std::nullopt, out, changed, &err));
        QVERIFY(!changed);
        QVERIFY(out.params == source.params);
    }

    // 外部代理（规则 6）：残缺或超量的蒙版整块跳过蒙版部分，保留照片已有蒙版并在 clamped_fields 报告 local.masks，其余字段继续应用。
    const auto apply = [&](const QJsonObject& masks, rawlab::DarkroomState& st) -> rawlab::AgentApplyResult {
        return rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("local.masks"), masks.value(QStringLiteral("layers"))}, {QStringLiteral("light.exposure"), 1.0}},
            st, catalog, QStringLiteral("absolute"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    };
    rawlab::DarkroomState agentState{};
    agentState.params.rasterInput = true;
    const auto okRes = apply(rasterMasks(good), agentState);
    QVERIFY(!okRes.maskRefused);
    QCOMPARE(firstRaster(agentState.params.localMasks.toJson()), good);
    const rawlab::DarkroomState untouched = agentState;
    QJsonObject tooMany = rasterMasks(rasterObject(2048, 2048, QStringLiteral("AAAA")));
    QJsonArray layers = tooMany.value(QStringLiteral("layers")).toArray();
    layers.append(layers.at(0));
    layers.append(layers.at(0));
    tooMany.insert(QStringLiteral("layers"), layers);
    const auto tooManyRes = apply(tooMany, agentState);
    QVERIFY(tooManyRes.maskRefused);
    QVERIFY(tooManyRes.clampedFields.contains(QStringLiteral("local.masks")));
    QVERIFY(tooManyRes.appliedFields.contains(QStringLiteral("light.exposure")));
    QVERIFY(agentState.params.localMasks == untouched.params.localMasks);
    for (const QJsonObject& bad : damaged) {
        if (bad.isEmpty()) continue;  // 没有 data 时从照片当前的蒙版补齐，见 testAgentsEditImageMasksWithoutTheirData
        // Order 14 规则：用户滑块 feather 超界钳位到 100；已知栅格上可选字段传 null 视为未指定。
        if (bad.value(QStringLiteral("feather")).toDouble() == 100.5) {
            rawlab::DarkroomState clampState = untouched;
            const auto clampRes = apply(rasterMasks(bad), clampState);
            QVERIFY(!clampRes.maskRefused);
            QCOMPARE(firstRaster(clampState.params.localMasks.toJson()).value(QStringLiteral("feather")).toDouble(), 100.0);
            continue;
        }
        if (bad.value(QStringLiteral("rect")).isNull() || bad.value(QStringLiteral("source")).isNull() ||
            bad.value(QStringLiteral("data")).isNull()) {
            if (bad.value(QStringLiteral("data")).isNull()) {
                rawlab::DarkroomState freshState{};
                freshState.params.rasterInput = true;
                QVERIFY(apply(rasterMasks(bad), freshState).maskRefused);
            }
            continue;
        }
        const auto badRes = apply(rasterMasks(bad), agentState);
        QVERIFY2(badRes.maskRefused, QJsonDocument(bad).toJson().constData());
        QVERIFY(badRes.clampedFields.contains(QStringLiteral("local.masks")));
        QVERIFY(agentState.params.localMasks == untouched.params.localMasks);
    }

    // 库里已经损坏的蒙版：核心拒绝渲染并报错，但编辑和保存都不丢掉它；用户可以从面板里删除后继续。
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    int index = 0;
    for (const QJsonObject& bad : {flippedByte, withRasterField(good, "encoding", QStringLiteral("zlib-r16"))}) {
        const QString photo = createSyntheticTestPng(tmp.filePath(QStringLiteral("bad%1.png").arg(index++)));
        QVERIFY2(writeEditWithCoreCli(tmp, dataDir, photo, true, rasterMasks(good), err), qPrintable(err));
        {
            StoreHandle store(dataDir);
            QJsonObject record = store.record(photo);
            QJsonObject state = record.value(QStringLiteral("state")).toObject();
            QJsonObject settings = state.value(QStringLiteral("settings")).toObject();
            settings.insert(QStringLiteral("localMasks"), rasterMasks(bad));
            state.insert(QStringLiteral("settings"), settings);
            record.insert(QStringLiteral("state"), state);
            QVERIFY(store.write(photo, record));
        }
        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir);
        ctrl.setAutoSaveTimerEnabled(false);
        const auto settle = [&] {
            QVERIFY(ctrl.worker().waitForIdle(30000));
            QCoreApplication::processEvents();
        };
        ctrl.openFile(photo);
        settle();
        QVERIFY(!ctrl.errorMessage().isEmpty());
        QCOMPARE(ctrl.localTools()->layerCount(), 1);
        ctrl.setExposureEv(0.5, false);
        QVERIFY(ctrl.flushPendingSave());
        const QJsonObject saved = storedSettings(dataDir, photo);
        QCOMPARE(saved.value(QStringLiteral("exposure")).toDouble(), 0.5);
        QCOMPARE(firstRaster(saved.value(QStringLiteral("localMasks")).toObject()), bad);
        ctrl.localTools()->removeLayer(0);
        settle();
        QVERIFY2(ctrl.errorMessage().isEmpty(), qPrintable(ctrl.errorMessage()));
        QVERIFY(ctrl.latestFrame() != nullptr);
    }
}

void LocalMasksSpotHealTests::testAgentsEditImageMasksWithoutTheirData() {
    const QString blobs[] = {QStringLiteral("eNpj+N/gAAAEQQHA"), QStringLiteral("eNr7z9DgAAAFQAHA")};
    const auto component = [&](const char* id, int blob) {
        const QJsonObject raster = withRasterField(rasterObject(2, 2, blobs[blob]), "source", QStringLiteral("test/%1").arg(blob));
        return QJsonObject{
            {QStringLiteral("id"), QString::fromLatin1(id)}, {QStringLiteral("kind"), QStringLiteral("raster")},
            {QStringLiteral("raster"), blob == 1 ? withRasterField(raster, "rect", QJsonArray{0.1, 0.25, 0.7, 1}) : raster}
        };
    };
    const auto layer = [](const char* id, const QJsonArray& components, double exposure) {
        return QJsonObject{
            {QStringLiteral("id"), QString::fromLatin1(id)}, {QStringLiteral("components"), components},
            {QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("exposure_ev"), exposure}}}
        };
    };
    rawlab::CatalogRepository catalog;
    rawlab::DarkroomState state{};
    state.params.rasterInput = true;
    const auto apply = [&](const QJsonValue& layers, const char* mode = "diff") {
        return rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("mask_stack"), layers}, {QStringLiteral("light.exposure"), 0.5}},
            state, catalog, QString::fromLatin1(mode), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    };
    const auto stored = [&] { return state.params.localMasks.toJson().value(QStringLiteral("layers")).toArray(); };
    (void)apply(QJsonArray{layer("subject", {component("person", 0), component("dog", 1)}, 0.5), layer("sky", {component("person", 1)}, -0.5)});
    const QJsonArray original = stored();
    const rawlab::DarkroomState start = state;

    const QJsonObject payload = rawlab::AgentParameterMapper::snapshotStatePayload(
        state, QStringLiteral("/a.png"), QStringLiteral("w"), false, false, QString());
    const QByteArray text = QJsonDocument(payload).toJson();
    for (const QString& blob : blobs) QVERIFY2(!text.contains(blob.toLatin1()), "the state must not carry mask data");
    const QJsonArray listed = payload.value(QStringLiteral("state_ui")).toObject().value(QStringLiteral("local.masks")).toArray();
    QCOMPARE(listed.size(), 2);
    QCOMPARE(firstRaster(QJsonObject{{QStringLiteral("layers"), listed}}),
             (QJsonObject{{QStringLiteral("width"), 2}, {QStringLiteral("height"), 2},
                          {QStringLiteral("encoding"), QStringLiteral("zlib-r8")}, {QStringLiteral("source"), QStringLiteral("test/0")}}));

    // 规则 7：把 get_state 返回的无 data 列表原样发回是零变化。
    for (const char* mode : {"diff", "absolute", "replace"}) {
        const auto res = apply(listed, mode);
        QVERIFY(!res.maskRefused);
        QCOMPARE(stored(), original);
        QVERIFY(!res.appliedFields.contains(QStringLiteral("local.masks")));
    }

    // 规则 1+4：只发新图层，已存图层原封不动，新图层追加在末尾。
    state = start;
    const auto addedRes = apply(QJsonArray{layer("haze", {QJsonObject{{QStringLiteral("id"), QStringLiteral("h")}, {QStringLiteral("kind"), QStringLiteral("radial_gradient")}}}, 0.2)});
    QVERIFY(!addedRes.maskRefused);
    QCOMPARE(stored().size(), 3);
    QCOMPARE(stored().at(0), original.at(0));
    QCOMPARE(stored().at(1), original.at(1));
    QCOMPARE(stored().at(2).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("haze"));

    // 规则 2+3：只点名一个组件的不透明度与一个滑块，其余组件、栅格与滑块全部保留。
    state = start;
    const auto patchRes = apply(QJsonDocument::fromJson(
        R"([{"id":"subject","components":[{"id":"person","opacity":40}],"adjustments":{"light.exposure":1.25}}])").array());
    QVERIFY(!patchRes.maskRefused);
    QCOMPARE(stored().at(0)[QStringLiteral("components")][0][QStringLiteral("opacity")].toDouble(), 40.0);
    QCOMPARE(stored().at(0)[QStringLiteral("adjustments")][QStringLiteral("exposure_ev")].toDouble(), 1.25);
    QCOMPARE(stored().at(1), original.at(1));

    // 规则 5：显式 remove 删图层；删光最后一个组件被拒（missing_data）；[] 与 null 都是无害空操作。
    state = start;
    const auto rmLayer = apply(QJsonDocument::fromJson(R"([{"id":"subject","remove":true}])").array());
    QVERIFY(!rmLayer.maskRefused);
    QCOMPARE(stored(), QJsonArray{original.at(1)});

    state = start;
    const auto rmLast = apply(QJsonDocument::fromJson(R"([{"id":"sky","components":[{"id":"person","remove":true}]}])").array());
    QVERIFY(rmLast.maskRefused);
    QCOMPARE(rmLast.maskRefusalReason, QStringLiteral("missing_data"));
    QCOMPARE(stored(), original);
    QVERIFY(rmLast.appliedFields.contains(QStringLiteral("light.exposure")));

    state = start;
    for (const QJsonValue& noop : {QJsonValue(QJsonArray{}), QJsonValue(QJsonValue::Null)}) {
        const auto noopRes = apply(noop);
        QVERIFY(!noopRes.maskRefused);
        QCOMPARE(stored(), original);
    }

    // 规则 6：不匹配的图像蒙版、未知 kind、超限等全部只跳过蒙版部分并保留原有蒙版，其余非蒙版字段照常生效。
    const std::pair<QByteArray, QString> refused[] = {
        {R"([{"id":"subject","components":[{"id":"person","kind":"raster","raster":{"width":3}}]}])", QStringLiteral("raster_mismatch")},
        {R"([{"id":"subject","components":[{"id":"person","kind":"raster","raster":{"source":"test/1"}}]}])", QStringLiteral("raster_mismatch")},
        {R"([{"id":"subject","components":[{"id":"person","kind":"raster","raster":{"rect":[0.1,0.25,0.7,1]}}]}])", QStringLiteral("raster_mismatch")},
        {R"([{"id":"subject","components":[{"id":"person","kind":"subject"}]}])", QStringLiteral("unknown_kind")},
        {R"([{"id":"cat","components":[{"id":"c","kind":"raster"}]}])", QStringLiteral("raster_mismatch")},
    };
    for (const auto& [editJson, expectedReason] : refused) {
        for (const char* mode : {"diff", "replace"}) {
            state = start;
            const auto res = apply(QJsonDocument::fromJson(editJson).array(), mode);
            QVERIFY2(res.maskRefused, editJson.constData());
            QCOMPARE(res.maskRefusalReason, expectedReason);
            QVERIFY(res.clampedFields.contains(QStringLiteral("local.masks")));
            QVERIFY(res.appliedFields.contains(QStringLiteral("light.exposure")));
            QCOMPARE(stored(), original);
        }
    }
}

void LocalMasksSpotHealTests::testAgentMaskIdsAndListsNextToImageMasks() {
    rawlab::CatalogRepository catalog;
    rawlab::DarkroomState state{};
    state.params.rasterInput = true;
    const auto edit = [&](const QString& changes) -> rawlab::AgentApplyResult {
        const QJsonDocument json = QJsonDocument::fromJson(changes.toUtf8());
        Q_ASSERT(json.isObject());
        return rawlab::AgentParameterMapper::applyChanges(json.object(), state, catalog, QStringLiteral("diff"),
            QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    };

    // 确定性最小空余 id 分配（mask-1, mask-2, ... 与 <layer>-c1, ...）。
    const auto r1 = edit(QStringLiteral(R"({"mask_stack":[{"id":"subject","components":[{"id":"person","kind":"raster","raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA"}}]},{"components":[{"kind":"radial_gradient"},{"kind":"linear_gradient"}]}]})"));
    QVERIFY(!r1.maskRefused);
    QCOMPARE(state.params.localMasks.layers.size(), size_t{2});
    QCOMPARE(state.params.localMasks.layers[0].id, std::string("subject"));
    QCOMPARE(state.params.localMasks.layers[1].id, std::string("mask-1"));
    QCOMPARE(state.params.localMasks.layers[1].components[0].id, std::string("mask-1-c1"));
    QCOMPARE(state.params.localMasks.layers[1].components[1].id, std::string("mask-1-c2"));

    // 重复 id 与两份非 null 蒙版列表均按规则 6 跳过蒙版部分、保留已有蒙版并报告准确原因码。
    const rawlab::LocalMaskStackState before = state.params.localMasks;
    const auto dupLayer = edit(QStringLiteral(R"({"mask_stack":[{"id":"subject","adjustments":{"light.exposure":0.1}},{"id":"subject","adjustments":{"light.exposure":0.2}}]})"));
    QVERIFY(dupLayer.maskRefused);
    QCOMPARE(dupLayer.maskRefusalReason, QStringLiteral("duplicate_id"));
    QCOMPARE(state.params.localMasks, before);

    const auto dupComp = edit(QStringLiteral(R"({"mask_stack":[{"id":"subject","components":[{"id":"person","opacity":50},{"id":"person","opacity":60}]}]})"));
    QVERIFY(dupComp.maskRefused);
    QCOMPARE(dupComp.maskRefusalReason, QStringLiteral("duplicate_id"));
    QCOMPARE(state.params.localMasks, before);

    const auto twoLists = edit(QStringLiteral(R"({"local_masks":[{"id":"a","kind":"radial"}],"mask_stack":[{"id":"b","kind":"linear"}],"light.exposure":0.5})"));
    QVERIFY(twoLists.maskRefused);
    QCOMPARE(twoLists.maskRefusalReason, QStringLiteral("multiple_lists"));
    QVERIFY(twoLists.clampedFields.contains(QStringLiteral("local.masks")));
    QVERIFY(twoLists.appliedFields.contains(QStringLiteral("light.exposure")));
    QCOMPARE(state.params.localMasks, before);

    // 四种写法都算蒙版部分，"masks" 也不例外。
    for (const char* key : {"local.masks", "mask_stack", "local_masks", "masks"}) {
        state.params.localMasks = before;
        const auto named = edit(QStringLiteral(R"({"%1":[{"id":"mask-1","enabled":false}]})").arg(QString::fromLatin1(key)));
        QVERIFY2(named.appliedFields.contains(QStringLiteral("local.masks")), key);
        QVERIFY2(!state.params.localMasks.layers[1].enabled, key);
    }

    // 旧版本存下的蒙版可能没有编号：列给代理的编号能点名，原样发回零变化。
    state.params.localMasks = before;
    for (auto& layer : state.params.localMasks.layers) {
        layer.id.clear();
        for (auto& component : layer.components) component.id.clear();
    }
    const rawlab::LocalMaskStackState unnamed = state.params.localMasks;
    const QJsonArray listed = rawlab::layersWithoutRasterData(unnamed);
    QCOMPARE(listed.at(0)[QStringLiteral("id")].toString(), QStringLiteral("mask-1"));
    QCOMPARE(listed.at(0)[QStringLiteral("components")][0][QStringLiteral("id")].toString(), QStringLiteral("mask-1-c1"));
    const auto echo = edit(QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("local.masks"), listed}}).toJson()));
    QVERIFY(!echo.maskRefused);
    QCOMPARE(state.params.localMasks, unnamed);
    QVERIFY(!edit(QStringLiteral(R"({"local.masks":[{"id":"mask-2","adjustments":{"light.exposure":0.5}}]})")).maskRefused);
    QCOMPARE(state.params.localMasks.layers.size(), size_t{2});
    QCOMPARE(state.params.localMasks.layers[1].adjustments.exposureEv, 0.5f);
    QCOMPARE(state.params.localMasks.layers[0].components[0].raster->json, before.layers[0].components[0].raster->json);
}

void LocalMasksSpotHealTests::testReplaceModePreservesUserWork() {
    rawlab::CatalogRepository catalog;
    rawlab::DarkroomState state{};
    state.params.rasterInput = false;
    state.params.exposureEv = 1.2f;
    state.params.contrast = 0.35f;
    state.params.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonDocument::fromJson(
        R"({"layers":[{"id":"subject","name":"Subject","components":[{"id":"person","kind":"raster","op":"add","raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA","source":"test/0"}}],"adjustments":{"exposure_ev":0.6}}]})"
    ).object());
    rawlab::SpotHealItemState heal{};
    heal.id = "dust-1";
    heal.radius = 0.02f;
    heal.target = rawlab::SpotHealPoint{0.4f, 0.3f};
    state.params.spotHeal.items.push_back(heal);
    state.params.geometry.cropX = 0.1;
    state.params.geometry.cropY = 0.15;
    state.params.geometry.cropWidth = 0.75;
    state.params.geometry.cropHeight = 0.70;
    state.params.geometry.straightenDegrees = 4.5;
    state.params.geometry.quarterTurns = 1;
    state.params.geometry.flipHorizontal = true;
    state.params.lensCorrection.distortion = true;
    state.params.lensCorrection.tca = true;
    state.params.lensCorrection.vignetting = true;
    state.params.aiDenoiseEnabled = true;
    state.params.aiDenoiseStrength = 65.0f;

    const rawlab::DarkroomState before = state;
    const QJsonObject changes{{QStringLiteral("light.exposure"), 0.4}};
    (void)rawlab::AgentParameterMapper::applyChanges(
        changes, state, catalog, QStringLiteral("replace"), QStringLiteral("ui"),
        false, false, std::nullopt, QStringLiteral("w"));
    QVERIFY(std::abs(state.params.exposureEv - 0.4f) < 1e-4f);
    QVERIFY(std::abs(state.params.contrast) < 1e-4f);
    QCOMPARE(state.params.localMasks, before.params.localMasks);
    QCOMPARE(state.params.spotHeal, before.params.spotHeal);
    QCOMPARE(state.params.geometry, before.params.geometry);
    QCOMPARE(state.params.lensCorrection, before.params.lensCorrection);
    QCOMPARE(state.params.aiDenoiseEnabled, true);
    QVERIFY(std::abs(state.params.aiDenoiseStrength - 65.0f) < 1e-4f);
}

void LocalMasksSpotHealTests::testShorthandMaskAdjustmentsPreserveUnnamedSlidersAndToneCurve() {
    rawlab::CatalogRepository catalog;
    const QJsonObject customCurve = QJsonDocument::fromJson(
        R"({"mode":"custom","points":[[0,0],[0.5,0.72],[1,1]]})").object();
    const QJsonObject richAdj{
        {QStringLiteral("exposure_ev"), 0.5},
        {QStringLiteral("contrast"), 0.25},
        {QStringLiteral("highlights"), -0.35},
        {QStringLiteral("shadows"), 0.4},
        {QStringLiteral("saturation"), 0.15},
        {QStringLiteral("clarity"), 0.3},
        {QStringLiteral("tone_curve"), customCurve}
    };

    rawlab::DarkroomState rasterState{};
    rasterState.params.rasterInput = true;
    rasterState.params.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonObject{{
        QStringLiteral("layers"), QJsonArray{QJsonObject{
            {QStringLiteral("id"), QStringLiteral("subject")},
            {QStringLiteral("name"), QStringLiteral("My Subject")},
            {QStringLiteral("enabled"), true},
            {QStringLiteral("inverted"), true},
            {QStringLiteral("amount"), 75.0},
            {QStringLiteral("components"), QJsonArray{QJsonObject{
                {QStringLiteral("id"), QStringLiteral("person")},
                {QStringLiteral("kind"), QStringLiteral("raster")},
                {QStringLiteral("op"), QStringLiteral("add")},
                {QStringLiteral("raster"), QJsonDocument::fromJson(
                    R"({"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA","source":"test/0"})").object()}
            }}},
            {QStringLiteral("adjustments"), richAdj}
        }}
    }});
    const QJsonObject rasterEdit{{
        QStringLiteral("local.masks"),
        QJsonDocument::fromJson(
            R"([{"id":"subject","adjustments":{"light.exposure":1.25,"light.contrast":1,"light.highlights":1,"light.shadows":-0.5}}])").array()
    }};
    const auto rRes = rawlab::AgentParameterMapper::applyChanges(
        rasterEdit, rasterState, catalog, QStringLiteral("diff"), QStringLiteral("ui"),
        true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(!rRes.maskRefused);
    QCOMPARE(rasterState.params.localMasks.layers.size(), size_t{1});
    const auto& rLayer = rasterState.params.localMasks.layers[0];
    QVERIFY(std::abs(rLayer.adjustments.exposureEv - 1.25f) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.contrast - 0.01f) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.highlights - (-0.01f)) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.shadows - (-0.005f)) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.saturation - 0.15f) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.clarity - 0.3f) < 1e-4f);
    QCOMPARE(rLayer.adjustments.toneCurve.mode, rawlab::ToneCurveMode::Custom);
    QCOMPARE(rLayer.adjustments.toneCurve.points.size(), size_t{3});
    QCOMPARE(rLayer.name, std::string("My Subject"));
    QVERIFY(rLayer.inverted);
    QVERIFY(std::abs(rLayer.amount - 75.0f) < 1e-4f);

    // 同一条目内双拼写异值拒绝（malformed）。
    const auto conflictRes = rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), QJsonDocument::fromJson(
            R"([{"id":"subject","adjustments":{"contrast":0.2,"light.contrast":50}}])").array()}},
        rasterState, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(conflictRes.maskRefused);
    QCOMPARE(conflictRes.maskRefusalReason, QStringLiteral("malformed"));

    // 超大 quarter_turns 在整数转换前取模限幅，不得产生 UB 或溢出。
    rawlab::DarkroomState hugeState{};
    hugeState.params.rasterInput = true;
    (void)rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("geometry.quarter_turns"), 1e30}},
        hugeState, catalog, QStringLiteral("absolute"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(hugeState.params.geometry.quarterTurns >= 0 && hugeState.params.geometry.quarterTurns <= 3);
}

void LocalMasksSpotHealTests::testImageMaskRefusalsLocalizedInUiAndEnglishInProtocol() {
    rawlab::CatalogRepository catalog;
    rawlab::DarkroomState state{};
    state.params.rasterInput = true;
    state.params.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonDocument::fromJson(
        R"({"layers":[{"id":"subject","components":[{"id":"person","kind":"raster","op":"add","raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA","source":"test/0"}}],"adjustments":{"exposure_ev":0.5}}]})"
    ).object());
    const QJsonArray listed = QJsonDocument::fromJson(R"([{"id":"subject","components":[{"id":"person","kind":"raster"}]}])").array();

    // 1. 图像蒙版不匹配 -> raster_mismatch，专用本地化提示。
    const auto badRaster = rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), QJsonDocument::fromJson(R"([{"id":"subject","components":[{"id":"person","kind":"raster","raster":{"width":99}}]}])").array()}},
        state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(badRaster.maskRefused);
    QCOMPARE(badRaster.maskRefusalReason, QStringLiteral("raster_mismatch"));
    QCOMPARE(badRaster.maskRefusalUi, rawlab::localizedText(QStringLiteral("找不到对应的图像蒙版，已保留当前照片中的蒙版。")));

    // 2. 重复编号 / 多份列表 -> 统一通用本地化提示。
    const auto dup = rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), QJsonDocument::fromJson(R"([{"id":"subject","adjustments":{"light.exposure":0.1}},{"id":"subject","adjustments":{"light.exposure":0.2}}])").array()}},
        state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(dup.maskRefused);
    QCOMPARE(dup.maskRefusalReason, QStringLiteral("duplicate_id"));
    QCOMPARE(dup.maskRefusalUi, rawlab::localizedText(QStringLiteral("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。")));

    const auto multi = rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), listed}, {QStringLiteral("mask_stack"), QJsonDocument::fromJson(R"([{"id":"z","kind":"radial"}])").array()}},
        state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(multi.maskRefused);
    QCOMPARE(multi.maskRefusalReason, QStringLiteral("multiple_lists"));
    QCOMPARE(multi.maskRefusalUi, rawlab::localizedText(QStringLiteral("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。")));
}

void LocalMasksSpotHealTests::testWholePhotoImageMaskRectMatchesCoreStoreContract() {
    rawlab::CatalogRepository catalog;
    rawlab::DarkroomState state{};
    state.params.rasterInput = true;

    const QJsonArray withWholeRect = QJsonDocument::fromJson(
        R"([{"id":"subject","components":[{"id":"dog","kind":"raster","op":"add","raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA","source":"test/1","rect":[0,0,1,1]}}]}])"
    ).array();
    const auto res1 = rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), withWholeRect}},
        state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(!res1.maskRefused);
    const QJsonObject storedRaster = state.params.localMasks.toJson()
        .value(QStringLiteral("layers")).toArray().at(0).toObject()
        .value(QStringLiteral("components")).toArray().at(0).toObject()
        .value(QStringLiteral("raster")).toObject();
    QVERIFY2(!storedRaster.contains(QStringLiteral("rect")), "whole-photo rect [0,0,1,1] must be omitted in stored JSON");

    const QJsonArray datalessWholeRect = QJsonDocument::fromJson(
        R"([{"id":"subject","components":[{"id":"dog","kind":"raster","raster":{"width":2,"height":2,"source":"test/1","rect":[0,0,1,1]}}]}])"
    ).array();
    const auto resWhole = rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), datalessWholeRect}},
        state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(!resWhole.maskRefused);
    const QJsonObject storedAfterWhole = state.params.localMasks.toJson()
        .value(QStringLiteral("layers")).toArray().at(0).toObject()
        .value(QStringLiteral("components")).toArray().at(0).toObject()
        .value(QStringLiteral("raster")).toObject();
    QVERIFY(!storedAfterWhole.contains(QStringLiteral("rect")));

    const QJsonArray datalessWrongRect = QJsonDocument::fromJson(
        R"([{"id":"subject","components":[{"id":"dog","kind":"raster","raster":{"width":2,"height":2,"source":"test/1","rect":[0,0,0.5,0.5]}}]}])"
    ).array();
    const auto res2 = rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), datalessWrongRect}},
        state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(res2.maskRefused);
    QCOMPARE(res2.maskRefusalReason, QStringLiteral("raster_mismatch"));
}

void LocalMasksSpotHealTests::testRandomInterleavedAgentAndUserEditsInvariant() {
    struct SplitMix64 {
        uint64_t state;
        uint64_t next() {
            state += 0x9E3779B97F4A7C15ULL;
            uint64_t z = state;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
            return z ^ (z >> 31);
        }
        int nextInt(int upper) { return static_cast<int>(next() % static_cast<uint64_t>(upper)); }
        double nextSigned(double maxAbs) {
            const double unit = static_cast<double>(next() % 2001ULL) / 1000.0 - 1.0;
            return std::round(unit * maxAbs * 100.0) / 100.0;
        }
    };

    rawlab::CatalogRepository catalog;
    rawlab::DarkroomState state{};
    state.params.rasterInput = true;
    state.params.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonDocument::fromJson(
        R"({"layers":[
            {"id":"subject","name":"Subject","enabled":true,"inverted":false,"amount":80,
             "components":[
                {"id":"person","kind":"raster","op":"add","raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA","source":"test/0","rect":[0.1,0.25,0.7,1]}},
                {"id":"dog","kind":"raster","op":"add","raster":{"width":3,"height":2,"encoding":"zlib-r8","data":"eJxjcGj4L6AAAAaDAfA=","source":"test/1"}},
                {"id":"stroke-1","kind":"brush","op":"add","enabled":true,"inverted":false,"opacity":100,
                 "brush":{"strokes":[{"radius":0.06,"feather":50,"flow":100,"density":100,"auto_mask":false,"erase":false,"points":[{"x":0.25,"y":0.35},{"x":0.45,"y":0.55}]}]}}
             ],
             "adjustments":{"exposure_ev":0.5,"contrast":0.25,"highlights":-0.3,"shadows":0.35,"clarity":0.2,"tone_curve":{"mode":"custom","points":[[0,0],[0.5,0.72],[1,1]]}}},
            {"id":"sky","name":"Sky","enabled":true,"inverted":false,"amount":90,
             "components":[{"id":"grad","kind":"linear_gradient","op":"add"}],
             "adjustments":{"exposure_ev":-0.4,"contrast":0.15,"saturation":-0.1,"tone_curve":{"mode":"custom","points":[[0,0],[0.45,0.32],[1,1]]}}}
        ]})"
    ).object());

    const auto listedLayers = [&](const rawlab::DarkroomState& s) -> QJsonArray {
        const QJsonObject snap = rawlab::AgentParameterMapper::snapshotStatePayload(s, QStringLiteral("/tmp/a.png"), QStringLiteral("w"), false, false, {});
        return snap.value(QStringLiteral("state_ui")).toObject().value(QStringLiteral("local.masks")).toArray();
    };

    SplitMix64 rng{0x5241574C41423432ULL};
    const QString modes[3] = {QStringLiteral("diff"), QStringLiteral("absolute"), QStringLiteral("replace")};
    for (int step = 0; step < 120; ++step) {
        if (step % 4 == 0) {
            const size_t idx = static_cast<size_t>(rng.nextInt(static_cast<int>(state.params.localMasks.layers.size())));
            state.params.localMasks.layers[idx].adjustments.shadows = static_cast<float>(rng.nextSigned(0.6));
        }
        const rawlab::DarkroomState before = state;
        const QString mode = modes[rng.nextInt(3)];
        const int action = rng.nextInt(5);
        if (action == 0) {
            const auto res = rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), listedLayers(before)}},
                state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QVERIFY(!res.maskRefused);
            QCOMPARE(state.params.localMasks, before.params.localMasks);
        } else if (action == 1) {
            const int idx = rng.nextInt(static_cast<int>(before.params.localMasks.layers.size()));
            const double newExp = rng.nextSigned(1.5);
            const QString id = QString::fromStdString(before.params.localMasks.layers[static_cast<size_t>(idx)].id);
            const QJsonArray patch{QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("light.exposure"), newExp}}}}};
            const auto res = rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), patch}},
                state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QVERIFY(!res.maskRefused);
            rawlab::LocalMaskStackState expected = before.params.localMasks;
            expected.layers[static_cast<size_t>(idx)].adjustments.exposureEv = static_cast<float>(newExp);
            QCOMPARE(state.params.localMasks.toJson(), expected.toJson());
        } else if (action == 2) {
            const auto addRes = rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), QJsonDocument::fromJson(R"([{"kind":"radial","adjustments":{"light.exposure":0.2}}])").array()}},
                state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QVERIFY(!addRes.maskRefused);
            QCOMPARE(state.params.localMasks.layers.size(), before.params.localMasks.layers.size() + 1u);
            const QString addedId = QString::fromStdString(state.params.localMasks.layers.back().id);
            const auto rmRes = rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), QJsonArray{QJsonObject{{QStringLiteral("id"), addedId}, {QStringLiteral("remove"), true}}}}},
                state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QVERIFY(!rmRes.maskRefused);
            QCOMPARE(state.params.localMasks, before.params.localMasks);
        } else if (action == 3) {
            const auto badRes = rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{
                    {QStringLiteral("local.masks"), QJsonDocument::fromJson(R"([{"id":"subject","components":[{"id":"person","raster":{"width":999}}]}])").array()},
                    {QStringLiteral("geometry.straighten_degrees"), rng.nextSigned(5.0)}
                },
                state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QVERIFY(badRes.maskRefused);
            QVERIFY(badRes.appliedFields.contains(QStringLiteral("geometry.straighten_degrees")));
            QCOMPARE(state.params.localMasks, before.params.localMasks);
        } else {
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("light.exposure"), rng.nextSigned(0.5)}},
                state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(state.params.localMasks, before.params.localMasks);
        }
    }
}

// 回放 Shared/fixtures/agent-mask-edits-v1.json 全部 client_smoke 用例，经真实 AgentParameterMapper 入口验证与核心完全一致。
void LocalMasksSpotHealTests::testAgentEditsWithoutImageMasksStayAsTheyWere() {
    QFile fixFile(QDir(QStringLiteral(RAWLAB_SOURCE_ROOT)).filePath(QStringLiteral("Shared/fixtures/agent-mask-edits-v1.json")));
    QVERIFY(fixFile.open(QIODevice::ReadOnly));
    const QJsonObject rootObj = QJsonDocument::fromJson(fixFile.readAll()).object();
    const QJsonObject presets = rootObj.value(QStringLiteral("stored_presets")).toObject();
    const QJsonArray allCases = rootObj.value(QStringLiteral("cases")).toArray();
    int smokeCount = 0;
    rawlab::CatalogRepository catalog;

    for (const QJsonValue& cv : allCases) {
        const QJsonObject c = cv.toObject();
        if (!c.value(QStringLiteral("client_smoke")).toBool(false)) continue;
        ++smokeCount;
        const QString id = c.value(QStringLiteral("id")).toString();
        const QString storedKey = c.value(QStringLiteral("stored")).toString();
        const rawlab::LocalMaskStackState stored = rawlab::LocalMaskStackState::fromJson(presets.value(storedKey).toObject()).normalized();
        rawlab::DarkroomState state{};
        state.params.rasterInput = true;
        state.params.localMasks = stored;

        const auto res = rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("local.masks"), c.value(QStringLiteral("edit"))}, {QStringLiteral("light.contrast"), 4.0}},
            state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
        QVERIFY2(res.appliedFields.contains(QStringLiteral("light.contrast")), qPrintable(id));
        QVERIFY2(res.maskEditReply.has_value(), qPrintable(id));

        const QString expectedReason = c.value(QStringLiteral("expected_reason")).toString();
        QCOMPARE(res.maskEditReply->value(QStringLiteral("reason")).toString(), expectedReason);
        if (expectedReason == QStringLiteral("ok")) {
            QVERIFY2(!res.maskRefused, qPrintable(id));
            const rawlab::LocalMaskStackState expected = c.value(QStringLiteral("expected_unchanged")).toBool(false)
                ? stored
                : rawlab::LocalMaskStackState::fromJson(c.value(QStringLiteral("expected_masks")).toObject()).normalized();
            QCOMPARE(state.params.localMasks.toJson(), expected.toJson());
            const QJsonObject counts = c.value(QStringLiteral("expected_counts")).toObject();
            QCOMPARE(res.maskEditReply->value(QStringLiteral("added")).toInt(), counts.value(QStringLiteral("added")).toInt());
            QCOMPARE(res.maskEditReply->value(QStringLiteral("changed")).toInt(), counts.value(QStringLiteral("changed")).toInt());
            QCOMPARE(res.maskEditReply->value(QStringLiteral("removed")).toInt(), counts.value(QStringLiteral("removed")).toInt());
        } else {
            QVERIFY2(res.maskRefused, qPrintable(id));
            QVERIFY2(res.clampedFields.contains(QStringLiteral("local.masks")), qPrintable(id));
            QCOMPARE(state.params.localMasks, stored);
        }
    }
    QVERIFY(smokeCount >= 15);
}

void LocalMasksSpotHealTests::testRasterMaskPanelNamesItWithoutOfferingToCreateIt() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    const QString photo = createSyntheticTestPng(tmp.filePath(QStringLiteral("a.png")));
    QString err;
    QVERIFY2(writeEditWithCoreCli(tmp, dataDir, photo, true, rasterMasks(rampRaster()), err), qPrintable(err));

    const QLocale previousLocale;
    for (const auto& [locale, label] : {std::pair{"zh_CN", "图像蒙版"}, std::pair{"en_US", "Image Mask"}}) {
        QLocale::setDefault(QLocale(QString::fromLatin1(locale)));
        const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(previousLocale); });
        QQmlApplicationEngine engine;
        engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        auto* ctrl = window->property("controller").value<rawlab::DevelopController*>();
        ctrl->setDataDir(dataDir);
        ctrl->setAutoSaveTimerEnabled(false);
        ctrl->openFile(photo);
        QVERIFY(ctrl->worker().waitForIdle(30000));
        window->findChild<QQuickItem*>(QStringLiteral("inspectorDock"))->setProperty("activeGroup", QStringLiteral("masks"));
        auto* lt = ctrl->localTools();
        lt->setSelectedLayerIndex(0);
        QCoreApplication::processEvents();

        QQuickItem* row = nullptr;
        QTRY_VERIFY((row = findVisualItem(window->contentItem(), QStringLiteral("maskCompRow_0"))) != nullptr);
        QVERIFY2(showsText(row, QString::fromUtf8(label)), label);
        for (const QString& button : {QStringLiteral("addMaskLayerButton_%1"), QStringLiteral("addCompButton_%1")}) {
            QVERIFY(findVisualItem(window->contentItem(), button.arg(5)) != nullptr);
            QVERIFY(findVisualItem(window->contentItem(), button.arg(6)) == nullptr);
        }
        const QString shotDir = qEnvironmentVariable("RAWLAB_TEST_SHOT_DIR");
        if (!shotDir.isEmpty()) QVERIFY(window->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("raster-%1.png").arg(QString::fromLatin1(locale)))));

        const QJsonObject before = ctrl->darkroomState().params.localMasks.toJson();
        (void)lt->addLayerWithComponent(6);
        (void)lt->addComponentToSelectedLayer(6, 0);
        QCOMPARE(QJsonDocument(ctrl->darkroomState().params.localMasks.toJson()).toJson().count("\"raster\": {"),
                 QJsonDocument(before).toJson().count("\"raster\": {"));
    }
}

using MaskSetup = std::function<void(rawlab::LocalToolsController*)>;
Q_DECLARE_METATYPE(MaskSetup)

void LocalMasksSpotHealTests::testStrokeRendersThePhotoOnlyWhenTheLayerHasAnEffect_data() {
    QTest::addColumn<MaskSetup>("setup");
    QTest::addColumn<bool>("changesPhoto");
    using Tools = rawlab::LocalToolsController;
    const auto exposed = [](const MaskSetup& more) -> MaskSetup {
        return [more](Tools* lt) {
            lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 1.5, false);
            more(lt);
        };
    };
    QTest::newRow("no adjustment") << MaskSetup([](Tools*) {}) << false;
    QTest::newRow("identity curve") << MaskSetup([](Tools* lt) { lt->setLocalToneCurveCustom(0, true); }) << false;
    QTest::newRow("layer off") << exposed([](Tools* lt) { lt->setLayerEnabled(0, false); }) << false;
    QTest::newRow("amount 0") << exposed([](Tools* lt) { lt->setLayerAmount(0, 0.0, false); }) << false;
    QTest::newRow("component off") << exposed([](Tools* lt) { lt->setComponentEnabled(0, 0, false); }) << false;
    QTest::newRow("component opacity 0") << exposed([](Tools* lt) { lt->setComponentOpacity(0, 0, 0.0, false); }) << false;
    QTest::newRow("adjusted") << exposed([](Tools*) {}) << true;
    QTest::newRow("adjusted by curve") << MaskSetup([](Tools* lt) {
        lt->setLocalToneCurveCustom(0, true);
        (void)lt->insertLocalToneCurvePoint(0, 0.5, 0.8, false);
    }) << true;
    QTest::newRow("inverted without component") << exposed([](Tools* lt) {
        lt->setComponentEnabled(0, 0, false);
        lt->setLayerInverted(0, true);
    }) << true;
}

void LocalMasksSpotHealTests::testStrokeRendersThePhotoOnlyWhenTheLayerHasAnEffect() {
    QFETCH(MaskSetup, setup);
    QFETCH(bool, changesPhoto);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    rawlab::DevelopController ctrl;
    ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl.setPreviewLongEdge(256);
    ctrl.openFile(createSyntheticTestPng(tmp.filePath(QStringLiteral("photo.png"))));
    QVERIFY(waitForSettledPhoto(ctrl));
    const QImage original = ctrl.latestFrame()->image;
    auto* lt = ctrl.localTools();
    QCOMPARE(lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::Brush)), 0);
    setup(lt);
    QVERIFY(waitForSettledPhoto(ctrl));

    const quint64 renders = photoRendersDuring(ctrl, [&] { paintStroke(lt, 0.5); });
    qInfo("photo renders for one stroke: %llu", static_cast<unsigned long long>(renders));
    if (changesPhoto) QVERIFY(renders >= 1u);
    else QCOMPARE(renders, 0u);

    // 不管有没有渲染，屏幕上的照片都要和这份编辑重新完整渲染的结果相同。
    const QImage shown = ctrl.latestFrame()->image;
    QVERIFY(!ctrl.latestFrame()->interactive);
    QCOMPARE(imageDiff(shown, rerenderedPhoto(ctrl)).max, 0);
    QCOMPARE(imageDiff(shown, original).max > 0, changesPhoto);
}

// 核心解不开任何一层的图像蒙版时整张照片都不渲染，关掉的图层也一样。
void LocalMasksSpotHealTests::testImageMasksOfIdleLayersCountAsPhotoChanges() {
    const auto switchedOff = [](const QJsonObject& raster) {
        auto stack = rawlab::LocalMaskStackState::fromJson(rasterMasks(raster));
        stack.layers.at(0).enabled = false;
        return stack;
    };
    const auto good = switchedOff(rampRaster());
    const auto damaged = switchedOff(rasterObject(96, 60, QStringLiteral("AAAA")));
    auto renamed = good;
    renamed.layers.at(0).name = "renamed";
    QVERIFY(good.rendersSamePixels(renamed));
    QVERIFY(!good.rendersSamePixels(damaged));
    QVERIFY(!damaged.rendersSamePixels({}));
}

void LocalMasksSpotHealTests::testIdleMaskEditsKeepHistorySavesAndLaterRendersCorrect() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    const QString photo = createSyntheticTestPng(tmp.filePath(QStringLiteral("photo.png")));
    rawlab::DevelopController ctrl;
    ctrl.setDataDir(dataDir);
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl.setPreviewLongEdge(256);
    ctrl.openFile(photo);
    QVERIFY(waitForSettledPhoto(ctrl));
    const QImage original = ctrl.latestFrame()->image;
    const auto luma = [&](double y) { return patchMeanLuma(ctrl.latestFrame()->image, 0.27, y); };
    const double plain = luma(0.3);
    auto* lt = ctrl.localTools();
    const auto strokes = [&] {
        return lt->selectedComponent().value(QStringLiteral("brush")).toMap().value(QStringLiteral("strokeCount")).toInt();
    };
    const auto overlayAlpha = [&](double y) {
        const QImage overlay = lt->maskOverlayImage();
        return overlay.isNull() ? 0 : overlay.pixelColor(int(overlay.width() * 0.27), int(overlay.height() * y)).alpha();
    };
    QCOMPARE(lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::Brush)), 0);
    QVERIFY(waitForSettledPhoto(ctrl));

    // 图层还没有调整：照片不渲染，叠加层、撤销和保存照常。
    QCOMPARE(photoRendersDuring(ctrl, [&] { paintStroke(lt, 0.3); }), 0u);
    QCOMPARE(strokes(), 1);
    QCOMPARE(ctrl.undoCount(), 2);
    QTRY_VERIFY(overlayAlpha(0.3) > 40);
    QVERIFY(ctrl.flushPendingSave());
    QVERIFY(QJsonDocument(storedSettings(dataDir, photo)).toJson().contains("\"strokes\""));
    QCOMPARE(photoRendersDuring(ctrl, [&] { ctrl.undo(); }), 0u);
    QCOMPARE(strokes(), 0);
    QTRY_COMPARE(overlayAlpha(0.3), 0);
    QCOMPARE(photoRendersDuring(ctrl, [&] { ctrl.redo(); }), 0u);
    QCOMPARE(strokes(), 1);
    QTRY_VERIFY(overlayAlpha(0.3) > 40);

    // 之后打开调整，以及跨过有效果和没效果两种状态的撤销，都要渲染出已画的笔触。
    QVERIFY(photoRendersDuring(ctrl, [&] { lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 2.0, false); }) >= 1u);
    QVERIFY(luma(0.3) > plain + 25.0);
    QVERIFY(photoRendersDuring(ctrl, [&] { ctrl.undo(); }) >= 1u);
    QCOMPARE(imageDiff(ctrl.latestFrame()->image, original).max, 0);
    QVERIFY(photoRendersDuring(ctrl, [&] { ctrl.redo(); }) >= 1u);
    QVERIFY(luma(0.3) > plain + 25.0);

    QVERIFY(photoRendersDuring(ctrl, [&] { lt->setLayerEnabled(0, false); }) >= 1u);
    QCOMPARE(imageDiff(ctrl.latestFrame()->image, original).max, 0);
    QCOMPARE(photoRendersDuring(ctrl, [&] { paintStroke(lt, 0.8); }), 0u);
    QVERIFY(photoRendersDuring(ctrl, [&] { lt->setLayerEnabled(0, true); }) >= 1u);
    QVERIFY(luma(0.8) > plain + 25.0);

    // 撤销的那一步还改了别的参数时照常渲染。
    ctrl.setExposureEv(0.4, false);
    QVERIFY(waitForSettledPhoto(ctrl));
    QVERIFY(photoRendersDuring(ctrl, [&] { ctrl.undo(); }) >= 1u);

    // 滑杆拖到有效果再拖回零松手：最后留下的必须是正式渲染，不是拖动中的预览帧。
    lt->resetLayerAdjustments(0);
    QVERIFY(waitForSettledPhoto(ctrl));
    lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 2.0, true);
    lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 0.0, true);
    lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 0.0, false);
    QVERIFY(waitForSettledPhoto(ctrl));
    QVERIFY(!ctrl.latestFrame()->interactive);
    QCOMPARE(imageDiff(ctrl.latestFrame()->image, original).max, 0);
}

void LocalMasksSpotHealTests::testStrokeWithEffectShowsFramesAndCoalescesToTheNewest() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    rawlab::DevelopController ctrl;
    ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl.openFile(createSyntheticTestPng(tmp.filePath(QStringLiteral("photo.png")), 1600, 1000));
    QVERIFY(waitForSettledPhoto(ctrl));
    auto* lt = ctrl.localTools();
    QCOMPARE(lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::Brush)), 0);
    lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 1.5, false);
    QVERIFY(waitForSettledPhoto(ctrl));

    QSignalSpy frames(&ctrl, &rawlab::DevelopController::frameReady);
    lt->beginBrushStroke(0.1, 0.5);
    QTRY_VERIFY(!frames.isEmpty());
    QVERIFY(frames.last().at(2).toBool());
    const uint64_t completed = ctrl.worker().completedCount();
    const quint64 scheduled = ctrl.currentParamEpoch();
    for (int i = 1; i <= 30; ++i) lt->appendBrushPoint(0.1 + 0.02 * i, 0.5);
    lt->endBrushStroke();
    QCOMPARE(ctrl.currentParamEpoch() - scheduled, 31u);
    QVERIFY(waitForSettledPhoto(ctrl));
    QVERIFY(ctrl.worker().completedCount() - completed < 31u);
    QVERIFY(!ctrl.latestFrame()->interactive);
    QVERIFY(patchMeanLuma(ctrl.latestFrame()->image, 0.65, 0.5) > patchMeanLuma(ctrl.latestFrame()->image, 0.65, 0.9) + 25.0);
}

void LocalMasksSpotHealTests::testDevelopingIndicatorIgnoresInteractionAndShortRenders() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString photo = createSyntheticTestPng(tmp.filePath(QStringLiteral("photo.png")));
    QQmlApplicationEngine engine;
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/RawLabLinux/Qml/Main.qml")));
    QVERIFY2(!engine.rootObjects().isEmpty(), "Failed to load Main.qml");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    QVERIFY(window != nullptr);
    auto* ctrl = window->property("controller").value<rawlab::DevelopController*>();
    QVERIFY(ctrl != nullptr);
    ctrl->setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl->setAutoSaveTimerEnabled(false);
    ctrl->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl->setPreviewLongEdge(256);
    const auto* bar = window->findChild<QQuickItem*>(QStringLiteral("statusBarRow"));
    QVERIFY(bar != nullptr);
    const QString developing = ctrl->trKey(QStringLiteral("正在显影…"));
    const auto shown = [&] { return showsText(bar, developing); };
    int shownCount = 0;
    const auto countShown = [&](const std::function<void()>& work) {
        shownCount = 0;
        bool last = shown();
        QTimer poll;
        const auto look = [&] {
            const bool now = shown();
            if (now && !last) ++shownCount;
            last = now;
        };
        QObject::connect(&poll, &QTimer::timeout, look);
        const auto busyWatch = QObject::connect(ctrl, &rawlab::DevelopController::busyChanged, look);
        poll.start(0);
        work();
        QObject::disconnect(busyWatch);
    };

    // 打开照片立即提示。
    ctrl->openFile(photo);
    QVERIFY(shown());
    QVERIFY(waitForSettledPhoto(*ctrl));
    QTRY_VERIFY(!shown());

    // 边画边渲染（含中途停顿）、拖滑杆，以及随后很快完成的正式渲染，都不闪提示。
    auto* lt = ctrl->localTools();
    QCOMPARE(lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::Brush)), 0);
    lt->setLocalAdjustment(0, QStringLiteral("exposureEv"), 1.5, false);
    QVERIFY(waitForSettledPhoto(*ctrl));
    countShown([&] {
        paintStroke(lt, 0.4);
        lt->beginBrushStroke(0.2, 0.6);
        QTest::qWait(200);
        lt->appendBrushPoint(0.4, 0.6);
        lt->endBrushStroke();
        QVERIFY(waitForSettledPhoto(*ctrl));
    });
    qInfo("indicator shown while painting two strokes: %d", shownCount);
    QCOMPARE(shownCount, 0);
    countShown([&] {
        for (int i = 1; i <= 10; ++i) {
            ctrl->setExposureEv(0.05 * i, true);
            QTest::qWait(10);
        }
        ctrl->setExposureEv(0.5, false);
        QVERIFY(waitForSettledPhoto(*ctrl));
    });
    qInfo("indicator shown while dragging a slider: %d", shownCount);
    QCOMPARE(shownCount, 0);

    // 取样回调在渲染线程里执行，用它卡住线程，后面排队的照片渲染就有了可控的时长。
    QCOMPARE(lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::ColorRange)), 1);
    QVERIFY(waitForSettledPhoto(*ctrl));
    QSemaphore held;
    QSemaphore resume;
    ctrl->worker().setRangeSampleCallback([&](const rawlab::RangeSampleResult&) {
        held.release();
        resume.acquire();
    });
    const auto whileWorkerIsHeld = [&](const std::function<void()>& work) {
        const auto release = qScopeGuard([&] { resume.release(); });
        lt->sampleRangeAtOutputNorm(0.25, 0.5);
        QVERIFY(held.tryAcquire(1, 20000));
        work();
    };

    // 普通重渲染满约 350 毫秒才提示，真实忙碌状态从头到尾都在。
    whileWorkerIsHeld([&] {
        QElapsedTimer clock;
        clock.start();
        ctrl->setExposureEv(1.0, false);
        QVERIFY(ctrl->busy());
        QVERIFY(!shown());
        QTRY_VERIFY_WITH_TIMEOUT(shown(), 5000);
        QVERIFY2(clock.elapsed() >= 340, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(ctrl->busy());
    });
    QVERIFY(waitForSettledPhoto(*ctrl));
    QTRY_VERIFY(!shown());

    // 拖动期间渲染再慢也不提示；松手后重新计时。
    whileWorkerIsHeld([&] {
        countShown([&] {
            for (int i = 1; i <= 12; ++i) {
                ctrl->setContrast(0.01 * i, true);
                QTest::qWait(50);
            }
            QTest::qWait(450);
        });
        QVERIFY(ctrl->busy());
        QCOMPARE(shownCount, 0);
        QElapsedTimer clock;
        clock.start();
        ctrl->setContrast(0.12, false);
        QVERIFY(!shown());
        QTRY_VERIFY_WITH_TIMEOUT(shown(), 5000);
        QVERIFY2(clock.elapsed() >= 340, qPrintable(QString::number(clock.elapsed())));
    });
    QVERIFY(waitForSettledPhoto(*ctrl));
    QTRY_VERIFY(!shown());

    // 更换处理版本是长任务，立即提示。
    whileWorkerIsHeld([&] {
        ctrl->setProcessingVersion(3);
        QVERIFY(shown());
    });
    QVERIFY(waitForSettledPhoto(*ctrl));
    QTRY_VERIFY(!shown());
}

using PhotoEdit = std::function<void(rawlab::DevelopController&)>;
Q_DECLARE_METATYPE(PhotoEdit)

void LocalMasksSpotHealTests::testIdleMaskEditsRetryAPhotoThatFailedToRender_data() {
    QTest::addColumn<int>("kind");
    QTest::addColumn<PhotoEdit>("edit");
    QTest::addColumn<bool>("beforeView");
    using Kind = rawlab::MaskComponentKind;
    using Ctrl = rawlab::DevelopController;
    const auto rows = [](const char* name, Kind kind, const PhotoEdit& edit) {
        QTest::addRow("%s", name) << static_cast<int>(kind) << edit << false;
        QTest::addRow("%s after the before view", name) << static_cast<int>(kind) << edit << true;
    };
    rows("rename", Kind::Brush, [](Ctrl& c) { c.localTools()->setLayerName(0, QStringLiteral("renamed")); });
    rows("paint", Kind::Brush, [](Ctrl& c) { paintStroke(c.localTools(), 0.5); });
    rows("undo", Kind::Brush, [](Ctrl& c) { c.undo(); });
    rows("layer amount slider", Kind::Brush, [](Ctrl& c) {
        c.localTools()->setLayerAmount(0, 60.0, true);
        c.localTools()->setLayerAmount(0, 60.0, false);
    });
    rows("component opacity slider", Kind::Brush, [](Ctrl& c) {
        c.localTools()->setComponentOpacity(0, 0, 60.0, true);
        c.localTools()->setComponentOpacity(0, 0, 60.0, false);
    });
    rows("gradient handle", Kind::RadialGradient, [](Ctrl& c) {
        c.localTools()->setRadialParams(0, 0, 0.4, 0.4, 0.2, 0.2, 0.0, 50.0, 50.0, true);
        c.localTools()->setRadialParams(0, 0, 0.4, 0.4, 0.2, 0.2, 0.0, 50.0, 50.0, false);
    });
    rows("range slider", Kind::LuminanceRange, [](Ctrl& c) {
        c.localTools()->setLuminanceRange(0, 0, 0.3, 0.9, 0.1, 0.1, true);
        c.localTools()->setLuminanceRange(0, 0, 0.3, 0.9, 0.1, 0.1, false);
    });
}

// 渲染失败的照片没有可沿用的画面：不影响画面的蒙版编辑也要重新渲染，中间看过原图也一样。
void LocalMasksSpotHealTests::testIdleMaskEditsRetryAPhotoThatFailedToRender() {
    QFETCH(int, kind);
    QFETCH(PhotoEdit, edit);
    QFETCH(bool, beforeView);
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString photo = tmp.filePath(QStringLiteral("photo.dng"));
    rawlab::DevelopController ctrl;
    ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl.setPreviewLongEdge(256);
    ctrl.openFile(photo);
    QCOMPARE(ctrl.localTools()->addLayerWithComponent(kind), 0);
    QVERIFY(drainWorker(ctrl));
    QVERIFY(!ctrl.errorMessage().isEmpty());
    QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photo));
    if (beforeView) {
        ctrl.setComparingBefore(true);
        QVERIFY(drainWorker(ctrl));
        ctrl.setComparingBefore(false);
        QVERIFY(!ctrl.errorMessage().isEmpty());
    }

    edit(ctrl);
    QVERIFY(waitForSettledPhoto(ctrl));
    // 画面回来了，但打开时文件不在，保存过的调整还没读到：原因和“重试”要留着。
    QCOMPARE(ctrl.errorMessage(), ctrl.trKey(QStringLiteral("无法读取已保存的调整，原有记录未被覆盖。")));
    QVERIFY(ctrl.latestFrame() != nullptr);
    QVERIFY(!ctrl.latestFrame()->interactive);
}

void LocalMasksSpotHealTests::testBeforeViewIsBusyUntilTheEditedPhotoIsNoLongerDue() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString photo = tmp.filePath(QStringLiteral("photo.dng"));
    rawlab::DevelopController ctrl;
    ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl.setPreviewLongEdge(256);
    ctrl.openFile(photo);
    QVERIFY(drainWorker(ctrl));
    QVERIFY(!ctrl.errorMessage().isEmpty());
    QVERIFY(!ctrl.busy());
    QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photo));
    ctrl.setComparingBefore(true);
    QVERIFY(ctrl.busy());
    QVERIFY(drainWorker(ctrl));
    QVERIFY(!ctrl.busy());
    QVERIFY(!ctrl.renderIndicatorVisible());

    ctrl.setComparingBefore(false);
    // 打开时文件不在，保存过的调整还没读到：先重试，之后的修改才会保存。
    QVERIFY(drainWorker(ctrl));
    ctrl.retryPreview();
    QVERIFY(waitForSettledPhoto(ctrl));
    ctrl.setExposureEv(0.4, false);
    // 带着已保存的编辑重新打开，原图就需要单独渲染。
    ctrl.openFile(photo);
    QVERIFY(waitForSettledPhoto(ctrl));
    ctrl.setComparingBefore(true);
    // 原图已经渲染好，但还排在事件队列里；这时又有了新的编辑。
    QVERIFY(ctrl.worker().waitForIdle(20000));
    ctrl.setExposureEv(0.8, false);
    std::optional<bool> busyAtBeforeView;
    connect(&ctrl, &rawlab::DevelopController::frameReady, this, [&](quint64, quint64 paramEpoch, bool) {
        if (paramEpoch < ctrl.currentParamEpoch()) busyAtBeforeView = ctrl.busy();
    });
    QVERIFY(waitForSettledPhoto(ctrl));
    QCOMPARE(busyAtBeforeView, std::optional<bool>(true));
}

// 原图对比会取消拖动后欠下的正式渲染，它自己的画面也不能顶替编辑后的照片。
void LocalMasksSpotHealTests::testBeforeViewDoesNotStandInForTheEditedPhoto() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString photo = createSyntheticTestPng(tmp.filePath(QStringLiteral("photo.png")));
    rawlab::DevelopController ctrl;
    ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
    ctrl.setPreviewLongEdge(256);
    ctrl.openFile(photo);
    QVERIFY(waitForSettledPhoto(ctrl));
    auto* lt = ctrl.localTools();
    QCOMPARE(lt->addLayerWithComponent(static_cast<int>(rawlab::MaskComponentKind::ColorRange)), 0);
    ctrl.setExposureEv(0.4, false);
    // 带着已保存的编辑重新打开，原图就需要单独渲染。
    ctrl.openFile(photo);
    QVERIFY(waitForSettledPhoto(ctrl));
    QCOMPARE(lt->layerCount(), 1);

    ctrl.setExposureEv(0.8, true);
    ctrl.setComparingBefore(true);
    QVERIFY(drainWorker(ctrl));
    ctrl.setComparingBefore(false);
    lt->setLayerAmount(0, 50.0, true);
    lt->setLayerAmount(0, 50.0, false);
    QVERIFY(waitForSettledPhoto(ctrl));
    QVERIFY(!ctrl.latestFrame()->interactive);

    // 编辑后的照片确实在渲染时，打开原图对比也不会多渲染一次。
    ctrl.openFile(photo);
    QVERIFY(waitForSettledPhoto(ctrl));
    lt->setSelectedLayerIndex(0);
    QSemaphore held;
    QSemaphore resume;
    ctrl.worker().setRangeSampleCallback([&](const rawlab::RangeSampleResult&) {
        held.release();
        resume.acquire();
    });
    const auto release = qScopeGuard([&] { resume.release(); });
    lt->sampleRangeAtOutputNorm(0.25, 0.5);
    QVERIFY(held.tryAcquire(1, 20000));
    ctrl.setExposureEv(1.2, false);
    ctrl.setComparingBefore(true);
    const quint64 scheduled = ctrl.currentParamEpoch();
    lt->setLayerName(0, QStringLiteral("renamed"));
    QCOMPARE(ctrl.currentParamEpoch(), scheduled);
    QVERIFY(ctrl.busy());
    resume.release();
    QVERIFY(waitForSettledPhoto(ctrl));
    QCOMPARE(ctrl.currentParamEpoch(), scheduled);
}

void LocalMasksSpotHealTests::testEscapeDuringADragPutsEverythingBack_data() {
    QTest::addColumn<int>("kind");
    QTest::addColumn<QPointF>("from");
    QTest::addColumn<QPointF>("to");
    QTest::addColumn<bool>("changesPhoto");
    QTest::newRow("linear start") << 0 << QPointF(0.5, 0.25) << QPointF(0.3, 0.6) << true;
    QTest::newRow("linear centre") << 0 << QPointF(0.5, 0.5) << QPointF(0.4, 0.8) << true;
    QTest::newRow("radial centre") << 1 << QPointF(0.5, 0.5) << QPointF(0.7, 0.6) << true;
    QTest::newRow("radial radius") << 1 << QPointF(0.75, 0.5) << QPointF(0.9, 0.5) << true;
    QTest::newRow("radial rotation") << 1 << QPointF(0.5, 0.205) << QPointF(0.7, 0.3) << false;
    QTest::newRow("brush") << 2 << QPointF(0.2, 0.7) << QPointF(0.8, 0.7) << true;
    QTest::newRow("spot") << -1 << QPointF(0.75, 0.5) << QPointF(0.4, 0.3) << true;
    QTest::newRow("spot source") << -1 << QPointF(0.6, 0.2) << QPointF(0.5, 0.3) << true;
    QTest::newRow("new spot stroke") << -1 << QPointF(0.3, 0.3) << QPointF(0.7, 0.3) << true;
}

void LocalMasksSpotHealTests::testEscapeDuringADragPutsEverythingBack() {
    QFETCH(int, kind);
    QFETCH(QPointF, from);
    QFETCH(QPointF, to);
    QFETCH(bool, changesPhoto);
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    w.add(kind);
    w.ctrl->setExposureEv(0.3, false);
    w.ctrl->undo();
    QVERIFY(w.settle());
    const QByteArray edit = w.edit();
    const int undos = w.ctrl->undoCount(), tool = w.lt->activeTool();
    const QImage photo = w.ctrl->latestFrame()->image, area = w.lt->maskOverlayImage();
    QCOMPARE(area.isNull(), kind < 0);
    QSignalSpy saves(w.ctrl, &rawlab::DevelopController::persistenceChanged);
    const auto verifyUntouched = [&] {
        QCOMPARE(w.edit(), edit);
        QCOMPARE(w.ctrl->undoCount(), undos);
        QCOMPARE(w.ctrl->redoCount(), 1);
        QCOMPARE(w.lt->activeTool(), tool);
        QCOMPARE(w.lt->selectedSpotIndex(), kind < 0 ? 0 : -1);
    };

    w.hold(from, to);
    QVERIFY(w.edit() != edit);
    QCOMPARE(w.ctrl->undoCount(), undos + 1);
    QVERIFY(waitForSettledPhoto(*w.ctrl));  // 停住不动，照片已经按拖了一半的样子渲染完
    QCOMPARE(imageDiff(w.ctrl->latestFrame()->image, photo).max > 0, changesPhoto);
    w.key(Qt::Key_Escape);
    verifyUntouched();
    if (QTest::currentTestFailed()) return;
    QTest::mouseMove(w.window, w.at(to - QPointF(0.1, 0.1)));
    w.release(w.at(to - QPointF(0.1, 0.1)));
    verifyUntouched();
    if (QTest::currentTestFailed()) return;
    QTest::qWait(400);  // 自动保存等 250 毫秒
    QCOMPARE(saves.count(), 0);
    QCOMPARE(w.stored(), edit);
    QVERIFY(w.settle());
    QVERIFY(!w.ctrl->latestFrame()->interactive);
    QCOMPARE(imageDiff(w.ctrl->latestFrame()->image, photo).max, 0);
    if (kind >= 0) QCOMPARE(imageDiff(w.lt->maskOverlayImage(), area).max, 0);

    // 接着再拖一次，照常只记一步、松手时只保存一次。
    w.hold(from, to);
    w.release(w.at(to));
    QCOMPARE(w.ctrl->undoCount(), undos + 1);
    QTRY_COMPARE(saves.count(), 1);
    QTest::qWait(400);
    QCOMPARE(saves.count(), 1);
    QVERIFY(w.edit() != edit);
    QCOMPARE(w.stored(), w.edit());
    w.key(Qt::Key_Z, Qt::ControlModifier);
    QCOMPARE(w.edit(), edit);
    w.key(Qt::Key_Escape);
    QCOMPARE(w.lt->activeTool(), static_cast<int>(rawlab::LocalToolsController::ToolNone));
}

void LocalMasksSpotHealTests::testClickingAHandleChangesNothing_data() {
    QTest::addColumn<int>("kind");
    QTest::addColumn<QList<QPointF>>("handles");
    QTest::newRow("linear") << 0 << QList<QPointF>{{0.5, 0.25}, {0.5, 0.75}, {0.5, 0.5}};
    QTest::newRow("radial") << 1 << QList<QPointF>{{0.5, 0.5}, {0.75, 0.5}, {0.25, 0.5}, {0.5, 0.75}, {0.5, 0.25}, {0.5, 0.205}};
    QTest::newRow("spot") << -1 << QList<QPointF>{{0.75, 0.5}, {0.6, 0.2}};
}

void LocalMasksSpotHealTests::testClickingAHandleChangesNothing() {
    QFETCH(int, kind);
    QFETCH(QList<QPointF>, handles);
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    w.add(kind);
    QVERIFY(w.settle());
    const QByteArray edit = w.edit();
    const int undos = w.ctrl->undoCount();
    QSignalSpy saves(w.ctrl, &rawlab::DevelopController::persistenceChanged);
    for (const QPointF& handle : handles) {
        const QPoint edge = w.at(handle) + QPoint(6, 4);
        w.press(edge);
        w.release(edge);
        QCOMPARE(w.edit(), edit);
        QCOMPARE(w.ctrl->undoCount(), undos);
    }
    QTest::qWait(400);
    QCOMPARE(saves.count(), 0);

    // 挪动一个像素就算拖动。
    for (const QPointF& handle : handles) {
        const QPoint edge = w.at(handle) + QPoint(6, 4);
        w.press(edge);
        QTest::mouseMove(w.window, edge + QPoint(1, 1));
        w.release(edge + QPoint(1, 1));
        QVERIFY(w.edit() != edit);
        QCOMPARE(w.ctrl->undoCount(), undos + 1);
        w.ctrl->undo();
        QCOMPARE(w.edit(), edit);
    }
}

// 撤销历史已满时放弃拖动，最早那一步仍然能撤销到。
void LocalMasksSpotHealTests::testEscapeKeepsTheOldestUndoStep() {
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    w.add(0);
    constexpr int kSteps = static_cast<int>(rawlab::EditHistoryLedger::kMaxSteps);
    for (int i = 0; i <= kSteps; ++i) w.ctrl->setExposureEv(0.01 * (i + 1), false);
    QCOMPARE(w.ctrl->undoCount(), kSteps);
    w.hold({0.5, 0.25}, {0.3, 0.6});
    w.key(Qt::Key_Escape);
    w.release(w.at({0.3, 0.6}));
    QCOMPARE(w.ctrl->undoCount(), kSteps);
    while (w.ctrl->canUndo()) w.ctrl->undo();
    QVERIFY(std::abs(w.ctrl->exposureEv() - 0.01) < 1e-6);
}

// 上一步还在等自动保存时就开始下一次拖动：先存好上一步，拖了一半的样子不写进去。
void LocalMasksSpotHealTests::testADragIsNotSavedBeforeTheRelease() {
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    w.add(0);
    QVERIFY(w.settle());
    for (const bool escape : {true, false}) {
        w.hold({0.5, 0.25}, {escape ? 0.4 : 0.5, 0.2});
        w.release(w.at({escape ? 0.4 : 0.5, 0.2}));
        const QByteArray first = w.edit();
        w.hold({0.5, 0.75}, {0.8, 0.9});
        QTest::qWait(400);
        QVERIFY(w.edit() != first);
        QTRY_COMPARE(w.stored(), first);
        if (escape) w.key(Qt::Key_Escape);
        w.release(w.at({0.8, 0.9}));
        QCOMPARE(w.edit() == first, escape);
        QTRY_COMPARE(w.stored(), w.edit());
        while (w.ctrl->undoCount() > 2) w.ctrl->undo();
        QVERIFY(w.settle());
    }
}

// 拖动中途存过一次、保存结果还没登记时放弃拖动，拖了一半的样子不能留在磁盘上。
void LocalMasksSpotHealTests::testEscapeTakesBackAHalfDragBeingSaved() {
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    w.add(-1);
    w.lt->setSpotItemRadius(0, 1.0, false);
    QVERIFY(w.settle());
    const QByteArray edit = w.edit();
    w.hold({0.75, 0.5}, {0.4, 0.3});
    w.key(Qt::Key_BracketRight);  // 半径已到上限，编辑不变，只触发一次自动保存
    QVERIFY(w.ctrl->drainPendingSaves());
    QVERIFY(w.stored() != edit);
    w.key(Qt::Key_Escape);
    w.release(w.at({0.4, 0.3}));
    QCOMPARE(w.edit(), edit);
    QTRY_COMPARE(w.stored(), edit);
}

void LocalMasksSpotHealTests::testInterruptedDragsLeaveNothingOpen() {
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    w.add(-1);
    QVERIFY(w.settle());
    const QByteArray edit = w.edit();
    const int undos = w.ctrl->undoCount();
    const auto finish = [&] {
        QTest::mouseMove(w.window, w.at({0.5, 0.7}));
        w.release(w.at({0.5, 0.7}));
    };

    // 拖动时按右键不会顺带改采样源。
    w.hold({0.75, 0.5}, {0.4, 0.3});
    w.press(w.at({0.4, 0.3}), Qt::RightButton);
    w.release(w.at({0.4, 0.3}), Qt::RightButton);
    w.key(Qt::Key_Escape);
    finish();
    QCOMPARE(w.edit(), edit);
    QCOMPARE(w.ctrl->undoCount(), undos);

    // 放弃之后按着鼠标继续移动，光标圆圈仍跟着指针。
    const auto circleAt = [&](const QPointF& norm) {
        QImage canvas(w.overlay->size().toSize(), QImage::Format_ARGB32_Premultiplied);
        canvas.fill(Qt::transparent);
        QPainter painter(&canvas);
        w.overlay->paint(&painter);
        const QPointF edge = w.overlay->mapFromScene(w.at(norm)) + QPointF(w.lt->spotRadius() * w.overlay->imageBounds().width(), 0.0);
        return canvas.pixelColor(edge.toPoint()).alpha() > 0;
    };
    w.hold({0.3, 0.3}, {0.6, 0.3});
    w.key(Qt::Key_Escape);
    QTest::mouseMove(w.window, w.at({0.5, 0.7}));
    QVERIFY(circleAt({0.5, 0.7}));
    QVERIFY(!circleAt({0.6, 0.3}));
    w.release(w.at({0.5, 0.7}));
    QCOMPARE(w.edit(), edit);

    // 拖动时撤销，拖动随之结束。
    w.hold({0.3, 0.3}, {0.6, 0.3});
    w.key(Qt::Key_Z, Qt::ControlModifier);
    finish();
    QCOMPARE(w.edit(), edit);
    QCOMPARE(w.ctrl->undoCount(), undos);
    QVERIFY(w.settle());

    // 画到一半改了半径：画好的部分留下，之后关掉工具不会再写一次。
    w.hold({0.3, 0.3}, {0.6, 0.3});
    w.key(Qt::Key_BracketRight);
    finish();
    QCOMPARE(w.lt->spotCount(), 3);
    const QByteArray kept = w.edit();
    QVERIFY(w.settle());
    QSignalSpy saves(w.ctrl, &rawlab::DevelopController::persistenceChanged);
    w.key(Qt::Key_Escape);
    QCOMPARE(w.lt->activeTool(), static_cast<int>(rawlab::LocalToolsController::ToolNone));
    QTest::qWait(400);
    QCOMPARE(saves.count(), 0);
    QCOMPARE(w.edit(), kept);

    // 拖着手柄时按住空格去平移：挪到的位置留下并自动保存，接着再拖就是另外一步。
    w.lt->setActiveTool(rawlab::LocalToolsController::ToolSpotHeal);
    const int steps = w.ctrl->undoCount();
    w.hold({0.75, 0.5}, {0.4, 0.3});
    QTest::keyPress(w.window, Qt::Key_Space);
    w.release(w.at({0.4, 0.3}));
    QTest::keyRelease(w.window, Qt::Key_Space);
    QVERIFY(w.edit() != kept);
    QTRY_COMPARE(w.stored(), w.edit());
    w.hold({0.4, 0.3}, {0.5, 0.4});
    w.release(w.at({0.5, 0.4}));
    QCOMPARE(w.ctrl->undoCount(), steps + 2);
}

void LocalMasksSpotHealTests::testADragStaysOnItsPhoto_data() {
    QTest::addColumn<int>("kind");
    QTest::addColumn<QPointF>("from");
    QTest::addColumn<QPointF>("to");
    QTest::newRow("held spot source") << -1 << QPointF(0.6, 0.2) << QPointF(0.6, 0.2);
    QTest::newRow("held spot") << -1 << QPointF(0.75, 0.5) << QPointF(0.75, 0.5);
    QTest::newRow("held gradient") << 0 << QPointF(0.5, 0.25) << QPointF(0.5, 0.25);
    QTest::newRow("held new spot") << -1 << QPointF(0.3, 0.3) << QPointF(0.3, 0.3);
    QTest::newRow("spot source") << -1 << QPointF(0.6, 0.2) << QPointF(0.5, 0.3);
    QTest::newRow("spot") << -1 << QPointF(0.75, 0.5) << QPointF(0.4, 0.3);
    QTest::newRow("gradient") << 0 << QPointF(0.5, 0.25) << QPointF(0.3, 0.6);
    QTest::newRow("radial gradient") << 1 << QPointF(0.75, 0.5) << QPointF(0.9, 0.5);
    QTest::newRow("brush") << 2 << QPointF(0.2, 0.7) << QPointF(0.8, 0.7);
    QTest::newRow("new spot stroke") << -1 << QPointF(0.3, 0.3) << QPointF(0.7, 0.3);
}

// 按着鼠标用方向键换照片，两张照片有同样的手柄：拖动停在原来的照片上，下一张既不改也不保存。
void LocalMasksSpotHealTests::testADragStaysOnItsPhoto() {
    QFETCH(int, kind);
    QFETCH(QPointF, from);
    QFETCH(QPointF, to);
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    const QString next = createSyntheticTestPng(w.tmp.filePath(QStringLiteral("photo2.png")));
    w.add(kind);
    QVERIFY(w.open(next));
    if (kind < 0) (void)w.lt->addSpotCircle(0.4, 0.4);
    else (void)w.lt->addLayerWithComponent(kind);
    const QByteArray nextEdit = w.edit();
    QVERIFY(w.open(w.photo));  // 刚打开的照片没有撤销历史
    w.lt->setActiveTool(kind < 0 ? rawlab::LocalToolsController::ToolSpotHeal : rawlab::LocalToolsController::ToolLocalMasks);
    const QByteArray edit = w.edit();
    const QPoint end = w.at(to - QPointF(0.1, 0.1));
    if (from == to) w.press(w.at(from));
    else w.hold(from, to);
    const QByteArray held = w.edit();
    QCOMPARE(held == edit, from == to);

    w.key(Qt::Key_Right);
    QCOMPARE(w.ctrl->currentPath(), next);
    QTest::mouseMove(w.window, end);
    w.release(end);
    QCOMPARE(w.edit(), nextEdit);
    QCOMPARE(w.ctrl->undoCount(), 0);
    QTest::qWait(400);
    QVERIFY(w.ctrl->drainPendingSaves());
    QCOMPARE(w.stored(next), nextEdit);
    QCOMPARE(w.stored(), held);
}

void LocalMasksSpotHealTests::testASliderDragStaysOnItsPhoto() {
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    const QString next = createSyntheticTestPng(w.tmp.filePath(QStringLiteral("photo2.png")), 324, 200);
    const QString last = createSyntheticTestPng(w.tmp.filePath(QStringLiteral("photo3.png")), 328, 200);
    QVERIFY(w.open(next));
    w.ctrl->setExposureEv(-1.0, false);
    QVERIFY(w.open(w.photo));
    QQuickItem* row = findVisualItem(w.window->contentItem(), QStringLiteral("exposureSliderRow"));
    QVERIFY(row);
    const auto sliders = row->findChildren<QQuickItem*>();
    const auto slider = std::find_if(sliders.cbegin(), sliders.cend(), [](const QQuickItem* c) { return c->inherits("QQuickSlider"); });
    QVERIFY(slider != sliders.cend());
    const QPoint middle = (*slider)->mapToScene({(*slider)->width() / 2, (*slider)->height() / 2}).toPoint();
    const auto hold = [&](int dx) {
        w.press(middle);
        QTest::mouseMove(w.window, middle + QPoint(dx / 2, 0));
        QTest::mouseMove(w.window, middle + QPoint(dx, 0));
        return w.ctrl->exposureEv();
    };
    const auto release = [&](int dx) {
        QTest::mouseMove(w.window, middle + QPoint(dx, 0));
        w.release(middle + QPoint(dx, 0));
    };

    const double held = hold(40);
    QVERIFY(held > 0.0);
    w.key(Qt::Key_Right);
    QCOMPARE(w.ctrl->currentPath(), next);
    release(60);
    QCOMPARE(w.ctrl->exposureEv(), -1.0);
    QCOMPARE(w.ctrl->undoCount(), 0);
    QVERIFY(w.open(w.photo));
    QCOMPARE(w.ctrl->exposureEv(), held);

    // 拖动时照片被关掉，松手的值也不会带到之后打开的照片上。
    QVERIFY(hold(80) > held);
    w.ctrl->clearPhoto();
    release(60);
    QVERIFY(w.open(last));
    QCOMPARE(w.ctrl->exposureEv(), 0.0);
}

// 按着手柄没动时，编辑被别的程序换掉。同一个序号的修复点已经不是原来那个，拖动怎么结束都不能改它。
void LocalMasksSpotHealTests::testAHeldHandleLeavesAnEditSavedElsewhereAlone() {
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    w.add(-1);
    QVERIFY(w.open(w.photo));
    w.lt->setActiveTool(rawlab::LocalToolsController::ToolSpotHeal);
    rawlab::DarkroomState theirs = w.ctrl->darkroomState();
    theirs.params.spotHeal.items[0].sourceMode = rawlab::SpotHealSourceMode::Auto;
    w.press(w.at({0.6, 0.2}));
    rawlab::EditStoreBridge other;
    other.setDataDir(w.tmp.filePath(QStringLiteral("data")));
    QString err;
    QVERIFY2(other.savePhotoEdit(w.photo, theirs, true, &err), qPrintable(err));
    w.ctrl->checkExternalStoreNow();
    QTRY_COMPARE(w.ctrl->darkroomState().params.spotHeal, theirs.params.spotHeal);
    QTest::keyPress(w.window, Qt::Key_Space);
    w.release(w.at({0.6, 0.2}));
    QTest::keyRelease(w.window, Qt::Key_Space);
    QCOMPARE(w.ctrl->darkroomState().params.spotHeal, theirs.params.spotHeal);
    QCOMPARE(w.ctrl->undoCount(), 0);
}

// 拖动时别的程序保存了这张照片的编辑：放弃拖动后没有要保留的改动，直接换成新的编辑。
void LocalMasksSpotHealTests::testEscapeTakesOverAnEditSavedElsewhereDuringTheDrag() {
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    w.add(0);
    QVERIFY(w.settle());
    rawlab::DarkroomState theirs = w.ctrl->darkroomState();
    theirs.params.exposureEv = 1.0f;
    w.hold({0.5, 0.25}, {0.3, 0.6});
    rawlab::EditStoreBridge other;
    other.setDataDir(w.tmp.filePath(QStringLiteral("data")));
    QString err;
    QVERIFY2(other.savePhotoEdit(w.photo, theirs, true, &err), qPrintable(err));
    w.ctrl->checkExternalStoreNow();
    QTRY_VERIFY(w.ctrl->externalReloadBannerVisible());
    QCOMPARE(w.ctrl->exposureEv(), 0.0);
    w.key(Qt::Key_Escape);
    QVERIFY(!w.ctrl->externalReloadBannerVisible());
    QCOMPARE(w.ctrl->exposureEv(), 1.0);
    w.release(w.at({0.3, 0.6}));
    QCOMPARE(w.stored(), w.edit());
    QCOMPARE(w.ctrl->darkroomState().params.localMasks, theirs.params.localMasks);
}

void LocalMasksSpotHealTests::testMaskAmountChangesTheMaskArea() {
    CanvasWindow w;
    QVERIFY(w.window && w.ready);
    w.add(0);
    QVERIFY(w.settle());
    const auto alpha = [&] {
        const QImage area = w.lt->maskOverlayImage();
        return area.isNull() ? -1 : area.pixelColor(area.width() / 2, area.height() / 10).alpha();
    };
    const int full = alpha();
    QVERIFY(full > 100);
    w.lt->setLayerAmount(0, 50.0, true);
    QTRY_VERIFY(std::abs(alpha() - full / 2) <= 2);
    w.lt->setLayerAmount(0, 0.0, false);
    QTRY_COMPARE(alpha(), 0);
}

QTEST_MAIN(LocalMasksSpotHealTests)
#include "local_masks_spot_heal_tests.moc"
