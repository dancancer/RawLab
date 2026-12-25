#include <QtTest/QtTest>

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
    const QJsonObject& masks, QString& outError
) {
    const QString request = tmp.filePath(QStringLiteral("sync.json"));
    return writeJsonFile(request, QJsonObject{
               {QStringLiteral("data_dir"), dataDir}, {QStringLiteral("photo_path"), photo},
               {QStringLiteral("is_raster"), isRaster},
               {QStringLiteral("adjustments"), QJsonObject{
                   {QStringLiteral("processing_version"), 4}, {QStringLiteral("local_masks"), masks}}}}) &&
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
        QStringLiteral("反选蒙版"), QStringLiteral("复制蒙版"), QStringLiteral("自动采样源"),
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

    // 2. Local Tone Curve double-click removes interior point without moving white endpoint (1, 1)
    lt->setLocalToneCurveCustom(0, true);
    QVERIFY(lt->insertLocalToneCurvePoint(0, 0.5, 0.7, false) == 1);
    QCoreApplication::processEvents();
    auto* curveMouse = window->findChild<QQuickItem*>(QStringLiteral("localToneCurveMouseArea"));
    QVERIFY(curveMouse != nullptr);
    QVERIFY2(curveMouse->width() > 60.0 && curveMouse->height() > 60.0,
             qPrintable(QStringLiteral("curveMouse size=%1x%2").arg(curveMouse->width()).arg(curveMouse->height())));
    const double pad = 6.0;
    const QPointF midPx(pad + 0.5 * (curveMouse->width() - 2.0 * pad) + 3.0,
                        pad + (1.0 - 0.7) * (curveMouse->height() - 2.0 * pad) - 2.0);
    QMouseEvent p1(QEvent::MouseButtonPress, midPx, midPx, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent r1(QEvent::MouseButtonRelease, midPx, midPx, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QMouseEvent p2(QEvent::MouseButtonPress, midPx, midPx, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent dbl(QEvent::MouseButtonDblClick, midPx, midPx, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent r2(QEvent::MouseButtonRelease, midPx, midPx, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(curveMouse, &p1);
    QCoreApplication::sendEvent(curveMouse, &r1);
    QCoreApplication::sendEvent(curveMouse, &p2);
    QCoreApplication::sendEvent(curveMouse, &dbl);
    QCoreApplication::sendEvent(curveMouse, &r2);
    const QVariantList ptsAfter = lt->selectedLayer().value(QStringLiteral("adjustments")).toMap()
                                      .value(QStringLiteral("toneCurvePoints")).toList();
    QCOMPARE(ptsAfter.size(), 2);
    QVERIFY(std::abs(ptsAfter.last().toMap().value(QStringLiteral("x")).toDouble() - 1.0) < 1e-4);
    QVERIFY(std::abs(ptsAfter.last().toMap().value(QStringLiteral("y")).toDouble() - 1.0) < 1e-4);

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
        QVERIFY2(writeEditWithCoreCli(tmp, dataDir, other, true, rasterMasks(raster), err), qPrintable(err));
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

    // 外部代理：残缺或超量的蒙版整次拒绝。
    const auto apply = [&](const QJsonObject& masks, rawlab::DarkroomState& st) {
        (void)rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("local.masks"), masks.value(QStringLiteral("layers"))}, {QStringLiteral("light.exposure"), 1.0}},
            st, catalog, QStringLiteral("absolute"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    };
    rawlab::DarkroomState agentState{};
    agentState.params.rasterInput = true;
    apply(rasterMasks(good), agentState);
    QCOMPARE(firstRaster(agentState.params.localMasks.toJson()), good);
    const rawlab::DarkroomState untouched = agentState;
    QJsonObject tooMany = rasterMasks(rasterObject(2048, 2048, QStringLiteral("AAAA")));
    QJsonArray layers = tooMany.value(QStringLiteral("layers")).toArray();
    layers.append(layers.at(0));
    layers.append(layers.at(0));
    tooMany.insert(QStringLiteral("layers"), layers);
    QVERIFY_THROWS_EXCEPTION(rawlab::AgentRpcException, apply(tooMany, agentState));
    for (const QJsonObject& bad : damaged) {
        if (bad.isEmpty()) continue;  // 没有 data 时从照片当前的蒙版补齐，见 testAgentsEditImageMasksWithoutTheirData
        QVERIFY_THROWS_EXCEPTION(rawlab::AgentRpcException, apply(rasterMasks(bad), agentState));
    }
    QVERIFY(agentState.params == untouched.params);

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
    const auto apply = [&](const QJsonArray& layers, const char* mode = "diff") {
        (void)rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("mask_stack"), layers}, {QStringLiteral("light.exposure"), 0.5}},
            state, catalog, QString::fromLatin1(mode), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    };
    const auto stored = [&] { return state.params.localMasks.toJson().value(QStringLiteral("layers")).toArray(); };
    apply(QJsonArray{layer("subject", {component("person", 0), component("dog", 1)}, 0.5), layer("sky", {component("person", 1)}, -0.5)});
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

    const auto withLayer = [](QJsonArray layers, qsizetype index, const std::function<void(QJsonObject&)>& change) {
        QJsonObject changed = layers.at(index).toObject();
        change(changed);
        layers.replace(index, changed);
        return layers;
    };
    const auto withComponent = [&](const QJsonArray& layers, const std::function<void(QJsonObject&)>& change) {
        return withLayer(layers, 0, [&](QJsonObject& target) {
            target.insert(QStringLiteral("components"), withLayer(target.value(QStringLiteral("components")).toArray(), 0, change));
        });
    };

    for (const char* mode : {"diff", "absolute", "replace"}) {
        apply(listed, mode);
        QCOMPARE(stored(), original);
    }
    QJsonArray added = listed;
    added.prepend(layer("haze", {QJsonObject{{QStringLiteral("id"), QStringLiteral("h")}, {QStringLiteral("kind"), QStringLiteral("radial_gradient")}}}, 0.2));
    apply(added);
    QCOMPARE(stored().size(), 3);
    QCOMPARE(stored().at(1), original.at(0));
    QCOMPARE(stored().at(2), original.at(1));

    const auto fade = [](QJsonObject& target) { target.insert(QStringLiteral("opacity"), 40.0); };
    apply(withComponent(listed, fade));
    QCOMPARE(stored(), withComponent(original, fade));
    const auto brighten = [](QJsonObject& target) {
        target.insert(QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("exposure_ev"), 1.25}});
    };
    apply(withLayer(listed, 0, brighten));
    QCOMPARE(stored(), withLayer(original, 0, brighten));
    apply(QJsonArray{listed.at(1), listed.at(0)});
    QCOMPARE(stored(), (QJsonArray{original.at(1), original.at(0)}));

    state = start;
    const auto rasterField = [](const char* key, const QJsonValue& value) {
        return [=](QJsonObject& target) {
            target.insert(QStringLiteral("raster"), withRasterField(target.value(QStringLiteral("raster")).toObject(), key, value));
        };
    };
    const QJsonArray refused[] = {
        withLayer(listed, 0, [](QJsonObject& target) { target.insert(QStringLiteral("id"), QStringLiteral("other")); }),
        withLayer(listed, 0, [](QJsonObject& target) { target.remove(QStringLiteral("id")); }),
        withLayer(listed, 0, [](QJsonObject& target) { target.remove(QStringLiteral("components")); }),
        withComponent(listed, [](QJsonObject& target) { target.insert(QStringLiteral("id"), QStringLiteral("cat")); }),
        withComponent(listed, [](QJsonObject& target) { target.remove(QStringLiteral("kind")); target.remove(QStringLiteral("raster")); }),
        withComponent(listed, [](QJsonObject& target) { target.insert(QStringLiteral("kind"), QStringLiteral("subject")); }),
        withComponent(listed, rasterField("width", 3)),
        withComponent(listed, rasterField("source", QStringLiteral("test/1"))),
        withComponent(listed, rasterField("rect", QJsonArray{0.1, 0.25, 0.7, 1})),
    };
    for (const QJsonArray& layers : refused) {
        for (const char* mode : {"diff", "replace"}) {
            try {
                apply(layers, mode);
                QFAIL("an unknown image mask must be refused");
            } catch (const rawlab::AgentRpcException& error) {
                QVERIFY2(QString::fromUtf8(error.what()).contains(QStringLiteral("Image mask not found")), error.what());
            }
            QVERIFY2(state.params == start.params, "a refused edit must change nothing");
        }
    }
    QJsonArray crowded;
    for (int index = 0; index < 16; ++index) crowded.append(layer("m", {}, 0.1));
    for (const QJsonValue& value : listed) crowded.append(value);
    QVERIFY_THROWS_EXCEPTION(rawlab::AgentRpcException, apply(crowded));
    QVERIFY(state.params == start.params);

    // 照片里有图像蒙版时，写在图层上的形状不能悄悄丢掉，缺少的 id 要补上。
    for (const bool hasList : {false, true}) {
        QJsonArray flat = listed;
        QJsonObject shape{{QStringLiteral("id"), QStringLiteral("new")}, {QStringLiteral("kind"), QStringLiteral("linear")}};
        if (hasList) shape.insert(QStringLiteral("components"), QJsonArray{});
        flat.append(shape);
        QVERIFY_THROWS_EXCEPTION(rawlab::AgentRpcException, apply(flat));
        QVERIFY(state.params == start.params);
    }
    QJsonArray unnamed = listed;
    unnamed.append(QJsonObject{{QStringLiteral("components"), QJsonArray{QJsonObject{{QStringLiteral("kind"), QStringLiteral("radial_gradient")}}}}});
    apply(unnamed);
    QCOMPARE(stored().at(2).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("mask-3"));
    QCOMPARE(stored().at(2)[QStringLiteral("components")][0][QStringLiteral("id")].toString(), QStringLiteral("mask-3-c1"));

    apply(withLayer(listed, 1, [](QJsonObject& target) { target.insert(QStringLiteral("components"), QJsonArray{}); }));
    QCOMPARE(stored().at(0), original.at(0));
    QVERIFY(stored().at(1).toObject().value(QStringLiteral("components")).toArray().isEmpty());
    QVERIFY_THROWS_EXCEPTION(rawlab::AgentRpcException, apply(listed));
    apply(QJsonArray{listed.at(0)});
    QCOMPARE(stored(), QJsonArray{original.at(0)});
}

// 新图层和组件拿到空着的 id，按 id 删除时只少它自己；重复的 id 和两份蒙版列表整次拒绝。
void LocalMasksSpotHealTests::testAgentMaskIdsAndListsNextToImageMasks() {
    const QString shape = QStringLiteral(R"({"kind":"radial_gradient","op":"add")");
    const auto image = [](const QString& id) {
        return QStringLiteral(R"({"id":"%1","kind":"raster","raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA"}})").arg(id);
    };
    const auto layer = [](const QString& id, const QStringList& components) {
        return QStringLiteral(R"({"id":"%1","components":[%2]})").arg(id, components.join(QLatin1Char(',')));
    };
    rawlab::CatalogRepository catalog;
    rawlab::DarkroomState state{};
    state.params.rasterInput = true;
    const auto edit = [&](const QString& changes) {
        const QJsonDocument json = QJsonDocument::fromJson(changes.toUtf8());
        QVERIFY2(json.isObject(), qPrintable(changes));
        (void)rawlab::AgentParameterMapper::applyChanges(json.object(), state, catalog, QStringLiteral("diff"),
            QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    };
    const auto ids = [&](const QStringList& layers) {
        edit(QStringLiteral(R"({"mask_stack":[%1]})").arg(layers.join(QLatin1Char(','))));
        QStringList stored;
        for (const auto& item : state.params.localMasks.layers) {
            QStringList components;
            for (const auto& component : item.components) components << QString::fromStdString(component.id);
            stored << QString::fromStdString(item.id) + QLatin1Char('[') + components.join(QLatin1Char(' ')) + QLatin1Char(']');
        }
        return stored.join(QLatin1Char(' '));
    };
    const QString bare = shape + QLatin1Char('}');
    const auto named = [&](const QString& id) { return shape + QStringLiteral(R"(,"id":"%1"})").arg(id); };

    QCOMPARE(ids({layer("subject", {image("person")}), layer("", {bare, bare})}), QStringLiteral("subject[person] mask-2[mask-2-c1 mask-2-c2]"));
    QCOMPARE(ids({layer("mask-2", {image("person")}), layer("", {bare}), layer("", {}), layer("mask-5", {bare, named("mask-5-c1"), named("mask-5-c4"), bare})}),
             QStringLiteral("mask-2[person] mask-6[mask-6-c1] mask-3[] mask-5[mask-5-c5 mask-5-c1 mask-5-c4 mask-5-c6]"));
    const QString head(61, QLatin1Char('x'));
    for (const QString& tail : {QString(), QStringLiteral("x"), QStringLiteral("xx"), QStringLiteral("xxx")}) {
        QCOMPARE(ids({layer(head + tail, {image("person"), bare, bare})}), head + tail + QStringLiteral("[person %1-c2 %1-c3]").arg(head));
    }
    const QString wide(21, QChar(0x8499));
    QCOMPARE(ids({layer(wide, {bare, image("person")})}), wide + QStringLiteral("[%1-c1 person]").arg(wide.left(20)));

    const QString start = layer("subject", {image("person")});
    QCOMPARE(ids({start}), QStringLiteral("subject[person]"));
    const rawlab::DarkroomState before = state;
    const QString listed = QStringLiteral(R"([{"id":"subject","components":[{"id":"person","kind":"raster"}]}])");
    const QString other = QStringLiteral(R"([{"id":"z","components":[]}])");
    const std::pair<QString, QString> refused[] = {
        {QStringLiteral(R"({"mask_stack":[%1,%2]})").arg(start, layer("subject", {bare})), QStringLiteral("Give each one its own id")},
        {QStringLiteral(R"({"mask_stack":[%1]})").arg(layer("a", {image("b"), named("b")})), QStringLiteral("Give each one its own id")},
        {QStringLiteral(R"({"mask_stack":[%1,%2]})").arg(layer(head + "xxxa", {image("b")}), layer(head + "xxxb", {})), QStringLiteral("Give each one its own id")},
        {QStringLiteral(R"({"local_masks":%1,"mask_stack":%2})").arg(listed, other), QStringLiteral("more than one mask list")},
        {QStringLiteral(R"({"local_masks":%1,"mask_stack":%2,"light.exposure":0.5})").arg(other, listed), QStringLiteral("more than one mask list")},
        {QStringLiteral(R"({"local.masks":null,"mask_stack":%1})").arg(other), QStringLiteral("more than one mask list")},
        {QStringLiteral(R"({"local.masks":null})"), QStringLiteral("must be an array or object")},
    };
    for (const auto& [changes, message] : refused) {
        try {
            edit(changes);
            QFAIL(qPrintable(QStringLiteral("must be refused: ") + changes));
        } catch (const rawlab::AgentRpcException& error) {
            QVERIFY2(QString::fromUtf8(error.what()).contains(message), error.what());
        }
        QVERIFY2(state.params == before.params, qPrintable(changes));
    }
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

    // Unconfirmed replace without local.masks on a masked photo succeeds without confirmation
    // when exposure/shadows stay in range, preserving user's masks and non-tone work.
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

    // 1. 含图像蒙版的图层用简写 adjustments 改曝光时，保留未点名滑块、色调曲线和图层元数据。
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
            R"([{"id":"subject","components":[{"id":"person","kind":"raster"}],"adjustments":{"light.exposure":1.25}}])").array()
    }};
    (void)rawlab::AgentParameterMapper::applyChanges(
        rasterEdit, rasterState, catalog, QStringLiteral("diff"), QStringLiteral("ui"),
        true, true, std::nullopt, QStringLiteral("w"));
    QCOMPARE(rasterState.params.localMasks.layers.size(), size_t{1});
    const auto& rLayer = rasterState.params.localMasks.layers[0];
    QVERIFY(std::abs(rLayer.adjustments.exposureEv - 1.25f) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.contrast - 0.25f) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.highlights - (-0.35f)) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.shadows - 0.4f) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.saturation - 0.15f) < 1e-4f);
    QVERIFY(std::abs(rLayer.adjustments.clarity - 0.3f) < 1e-4f);
    QCOMPARE(rLayer.adjustments.toneCurve.mode, rawlab::ToneCurveMode::Custom);
    QCOMPARE(rLayer.adjustments.toneCurve.points.size(), size_t{3});
    QCOMPARE(rLayer.name, std::string("My Subject"));
    QVERIFY(rLayer.inverted);
    QVERIFY(std::abs(rLayer.amount - 75.0f) < 1e-4f);

    // 2. 纯参数化蒙版图层用简写 adjustments 改曝光时，同样保留未点名滑块与色调曲线。
    rawlab::DarkroomState shapeState{};
    shapeState.params.rasterInput = true;
    shapeState.params.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonObject{{
        QStringLiteral("layers"), QJsonArray{QJsonObject{
            {QStringLiteral("id"), QStringLiteral("sky")},
            {QStringLiteral("name"), QStringLiteral("Sky")},
            {QStringLiteral("enabled"), true},
            {QStringLiteral("inverted"), false},
            {QStringLiteral("amount"), 85.0},
            {QStringLiteral("components"), QJsonArray{QJsonObject{
                {QStringLiteral("id"), QStringLiteral("grad")},
                {QStringLiteral("kind"), QStringLiteral("linear_gradient")},
                {QStringLiteral("op"), QStringLiteral("add")}
            }}},
            {QStringLiteral("adjustments"), richAdj}
        }}
    }});
    const QJsonObject shapeEdit{{
        QStringLiteral("local.masks"),
        QJsonDocument::fromJson(
            R"([{"id":"sky","components":[{"id":"grad","kind":"linear_gradient"}],"adjustments":{"light.exposure":-0.75}}])").array()
    }};
    (void)rawlab::AgentParameterMapper::applyChanges(
        shapeEdit, shapeState, catalog, QStringLiteral("diff"), QStringLiteral("ui"),
        true, true, std::nullopt, QStringLiteral("w"));
    QCOMPARE(shapeState.params.localMasks.layers.size(), size_t{1});
    const auto& sLayer = shapeState.params.localMasks.layers[0];
    QVERIFY(std::abs(sLayer.adjustments.exposureEv - (-0.75f)) < 1e-4f);
    QVERIFY(std::abs(sLayer.adjustments.contrast - 0.25f) < 1e-4f);
    QCOMPARE(sLayer.adjustments.toneCurve.mode, rawlab::ToneCurveMode::Custom);
    QCOMPARE(sLayer.name, std::string("Sky"));
    QVERIFY(std::abs(sLayer.amount - 85.0f) < 1e-4f);

    // 3. Finding 2 Probes 1-3: 未加前缀的 shadows=30、temperature=25，以及省略 components 均必须保留原有组件、滑块、曲线与元数据。
    const rawlab::DarkroomState skyBaseline = shapeState;
    for (const auto& [probeJson, expectedShadows, expectedTemp] : std::vector<std::tuple<QByteArray, float, float>>{
             {R"([{"id":"sky","components":[{"id":"grad","kind":"linear_gradient"}],"adjustments":{"shadows":30}}])", 0.30f, 0.0f},
             {R"([{"id":"sky","components":[{"id":"grad","kind":"linear_gradient"}],"adjustments":{"temperature":25}}])", 0.40f, 25.0f},
             {R"([{"id":"sky","adjustments":{"light.exposure":-0.75}}])", 0.40f, 0.0f},
             {R"([{"id":"sky","adjustments":{"temperature":25}}])", 0.40f, 25.0f},
         }) {
        rawlab::DarkroomState st = skyBaseline;
        (void)rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("local.masks"), QJsonDocument::fromJson(probeJson).array()}},
            st, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
        QCOMPARE(st.params.localMasks.layers.size(), size_t{1});
        const auto& l = st.params.localMasks.layers[0];
        QCOMPARE(l.components.size(), size_t{1});
        QCOMPARE(l.components[0].kind, rawlab::MaskComponentKind::LinearGradient);
        QVERIFY(std::abs(l.adjustments.contrast - 0.25f) < 1e-4f);
        QVERIFY(std::abs(l.adjustments.shadows - expectedShadows) < 1e-4f);
        QVERIFY(std::abs(l.adjustments.temperature - expectedTemp) < 1e-4f);
        QCOMPARE(l.adjustments.toneCurve.mode, rawlab::ToneCurveMode::Custom);
        QCOMPARE(l.name, std::string("Sky"));
        QVERIFY(std::abs(l.amount - 85.0f) < 1e-4f);
    }

    // 4. 4c No. 17: 带点号简写键始终按百分制解析（含 -1..1），纯名允许 -1..1，light.exposure 保持 EV。
    rawlab::DarkroomState dotState{};
    dotState.params.rasterInput = true;
    (void)rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), QJsonDocument::fromJson(
            R"([{"id":"m1","components":[{"id":"g1","kind":"linear_gradient"}],"adjustments":{"light.exposure":0.5,"light.contrast":1,"light.highlights":1,"light.shadows":-0.5,"effects.clarity":0.5}}])").array()}},
        dotState, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    const auto& dAdj = dotState.params.localMasks.layers[0].adjustments;
    QVERIFY(std::abs(dAdj.exposureEv - 0.5f) < 1e-5f);
    QVERIFY(std::abs(dAdj.contrast - 0.01f) < 1e-5f);
    QVERIFY(std::abs(dAdj.highlights - (-0.01f)) < 1e-5f);
    QVERIFY(std::abs(dAdj.shadows - (-0.005f)) < 1e-5f);
    QVERIFY(std::abs(dAdj.clarity - 0.005f) < 1e-5f);

    rawlab::DarkroomState plainState{};
    plainState.params.rasterInput = true;
    (void)rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), QJsonDocument::fromJson(
            R"([{"id":"m2","components":[{"id":"g2","kind":"linear_gradient"}],"adjustments":{"contrast":0.5,"highlights":1}}])").array()}},
        plainState, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(std::abs(plainState.params.localMasks.layers[0].adjustments.contrast - 0.5f) < 1e-5f);
    QVERIFY(std::abs(plainState.params.localMasks.layers[0].adjustments.highlights - 1.0f) < 1e-5f);

    // 5. 4c No. 22: 超大 quarter_turns 在整数转换前取模限幅，不得产生 UB 或溢出。
    rawlab::DarkroomState hugeState{};
    hugeState.params.rasterInput = true;
    (void)rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("geometry.quarter_turns"), 1e30}},
        hugeState, catalog, QStringLiteral("absolute"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    QVERIFY(hugeState.params.geometry.quarterTurns >= 0 && hugeState.params.geometry.quarterTurns <= 3);
    (void)rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("geometry.quarter_turns"), -1e30}},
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

    // 1. 找不到对应图像蒙版：对外 qMessage 保持英文，uiMessage 走 Shared/strings 本地化。
    try {
        (void)rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("local.masks"), QJsonDocument::fromJson(R"([{"id":"other","components":[{"id":"person","kind":"raster"}]}])").array()}},
            state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
        QFAIL("unknown image mask must throw");
    } catch (const rawlab::AgentRpcException& ex) {
        QVERIFY(ex.qMessage().contains(QStringLiteral("Image mask not found")));
        QCOMPARE(ex.uiMessage(), rawlab::localizedText(QStringLiteral("找不到对应的图像蒙版，已保留当前照片中的蒙版。")));
    }

    // 2. 重复编号：对外保持英文，uiMessage 本地化。
    try {
        QJsonArray dup = listed;
        dup.append(QJsonDocument::fromJson(R"({"id":"subject","components":[]})").object());
        (void)rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("local.masks"), dup}},
            state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
        QFAIL("duplicate mask id must throw");
    } catch (const rawlab::AgentRpcException& ex) {
        QVERIFY(ex.qMessage().contains(QStringLiteral("Give each one its own id")));
        QCOMPARE(ex.uiMessage(), rawlab::localizedText(QStringLiteral("存在重复的蒙版图层或组件编号，已保留当前照片中的蒙版。")));
    }

    // 3. 多份蒙版列表：对外保持英文，uiMessage 本地化。
    try {
        (void)rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("local.masks"), listed}, {QStringLiteral("mask_stack"), QJsonDocument::fromJson(R"([{"id":"z","components":[]}])").array()}},
            state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
        QFAIL("multiple mask lists must throw");
    } catch (const rawlab::AgentRpcException& ex) {
        QVERIFY(ex.qMessage().contains(QStringLiteral("more than one mask list")));
        QCOMPARE(ex.uiMessage(), rawlab::localizedText(QStringLiteral("已保留原有图像蒙版：本次修改包含多份蒙版列表。")));
    }
}

void LocalMasksSpotHealTests::testWholePhotoImageMaskRectMatchesCoreStoreContract() {
    rawlab::CatalogRepository catalog;
    rawlab::DarkroomState state{};
    state.params.rasterInput = true;

    // 1. 与核心存储一致：带 data 写入全图 rect=[0,0,1,1] 时规范化省略 rect。
    const QJsonArray withWholeRect = QJsonDocument::fromJson(
        R"([{"id":"subject","components":[{"id":"dog","kind":"raster","op":"add","raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA","source":"test/1","rect":[0,0,1,1]}}]}])"
    ).array();
    (void)rawlab::AgentParameterMapper::applyChanges(
        QJsonObject{{QStringLiteral("local.masks"), withWholeRect}},
        state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
    const QJsonObject storedRaster = state.params.localMasks.toJson()
        .value(QStringLiteral("layers")).toArray().at(0).toObject()
        .value(QStringLiteral("components")).toArray().at(0).toObject()
        .value(QStringLiteral("raster")).toObject();
    QVERIFY2(!storedRaster.contains(QStringLiteral("rect")), "whole-photo rect [0,0,1,1] must be omitted in stored JSON");

    // 2. 与核心存储一致：无 data 匹配时发送 rect=[0,0,1,1] 必须拒绝。
    const QJsonArray datalessWholeRect = QJsonDocument::fromJson(
        R"([{"id":"subject","components":[{"id":"dog","kind":"raster","raster":{"width":2,"height":2,"source":"test/1","rect":[0,0,1,1]}}]}])"
    ).array();
    try {
        (void)rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("local.masks"), datalessWholeRect}},
            state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
        QFAIL("data-less match with whole-photo rect [0,0,1,1] must be rejected to match core store");
    } catch (const rawlab::AgentRpcException& ex) {
        QVERIFY(ex.qMessage().contains(QStringLiteral("Image mask not found")));
    }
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
    state.params.exposureEv = 0.2f;
    state.params.contrast = 0.15f;
    state.params.saturation = 0.10f;
    state.params.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonDocument::fromJson(
        R"({"layers":[
            {"id":"subject","name":"Subject","enabled":true,"inverted":false,"amount":80,
             "components":[
                {"id":"person","kind":"raster","op":"add","raster":{"width":2,"height":2,"encoding":"zlib-r8","data":"eNpj+N/gAAAEQQHA","source":"test/0","rect":[0.1,0.25,0.7,1]}},
                {"id":"dog","kind":"raster","op":"add","raster":{"width":3,"height":2,"encoding":"zlib-r8","data":"eJxjcGj4L6AAAAaDAfA=","source":"test/1"}}
             ],
             "adjustments":{"exposure_ev":0.5,"contrast":0.25,"highlights":-0.3,"shadows":0.35,"clarity":0.2,"tone_curve":{"mode":"custom","points":[[0,0],[0.5,0.72],[1,1]]}}},
            {"id":"sky","name":"Sky","enabled":true,"inverted":false,"amount":90,
             "components":[{"id":"grad","kind":"linear_gradient","op":"add"}],
             "adjustments":{"exposure_ev":-0.4,"contrast":0.15,"saturation":-0.1,"tone_curve":{"mode":"custom","points":[[0,0],[0.45,0.32],[1,1]]}}}
        ]})"
    ).object());
    QCOMPARE(state.params.localMasks.layers.size(), size_t{2});
    rawlab::SpotHealItemState heal{};
    heal.id = "dust-1";
    heal.radius = 0.02f;
    heal.target = rawlab::SpotHealPoint{0.4f, 0.3f};
    state.params.spotHeal.items.push_back(heal);
    state.params.geometry.cropX = 0.1;
    state.params.geometry.cropY = 0.1;
    state.params.geometry.cropWidth = 0.8;
    state.params.geometry.cropHeight = 0.8;
    state.params.geometry.straightenDegrees = 3.0;
    state.params.geometry.quarterTurns = 1;
    state.params.lensCorrection.distortion = true;
    state.params.lensCorrection.tca = true;

    const auto listedLayers = [&](const rawlab::DarkroomState& s) -> QJsonArray {
        const QJsonObject snap = rawlab::AgentParameterMapper::snapshotStatePayload(s, QStringLiteral("/tmp/a.png"), QStringLiteral("w"), false, false, {});
        const QJsonValue masks = snap.value(QStringLiteral("state_ui")).toObject().value(QStringLiteral("local.masks"));
        return masks.isArray() ? masks.toArray() : masks.toObject().value(QStringLiteral("layers")).toArray();
    };

    SplitMix64 rng{0x5241574C41423432ULL};
    const QString modes[3] = {QStringLiteral("diff"), QStringLiteral("absolute"), QStringLiteral("replace")};

    // Phase 1 (120 步，无图像蒙版)：覆盖手绘画笔 + 线性渐变栈，检验 non-raster 路径下的简写与省略 components。
    rawlab::DarkroomState nonRaster{};
    nonRaster.params.rasterInput = true;
    nonRaster.params.exposureEv = 0.1f;
    nonRaster.params.contrast = 0.1f;
    nonRaster.params.localMasks = rawlab::LocalMaskStackState::fromJson(QJsonDocument::fromJson(
        R"({"layers":[
            {"id":"face","name":"Face","enabled":true,"inverted":false,"amount":85,
             "components":[{"id":"stroke-1","kind":"brush","op":"add","enabled":true,"inverted":false,"opacity":100,
               "brush":{"strokes":[{"radius":0.06,"feather":50,"flow":100,"density":100,"auto_mask":false,"erase":false,"points":[{"x":0.25,"y":0.35},{"x":0.45,"y":0.55}]}]}}],
             "adjustments":{"exposure_ev":0.3,"contrast":0.2,"highlights":-0.25,"shadows":0.35,"tone_curve":{"mode":"custom","points":[[0,0],[0.5,0.72],[1,1]]}}},
            {"id":"sky","name":"Sky","enabled":true,"inverted":false,"amount":90,
             "components":[{"id":"grad","kind":"linear_gradient","op":"add"}],
             "adjustments":{"exposure_ev":-0.3,"contrast":0.1,"tone_curve":{"mode":"custom","points":[[0,0],[0.45,0.32],[1,1]]}}}
        ]})"
    ).object());
    nonRaster.params.spotHeal = state.params.spotHeal;
    nonRaster.params.geometry = state.params.geometry;

    for (int step = 0; step < 120; ++step) {
        if (step % 4 == 0) {
            const size_t idx = static_cast<size_t>(rng.nextInt(static_cast<int>(nonRaster.params.localMasks.layers.size())));
            if (rng.nextInt(2) == 0) {
                nonRaster.params.localMasks.layers[idx].adjustments.shadows = static_cast<float>(rng.nextSigned(0.6));
            } else {
                nonRaster.params.localMasks.layers[idx].inverted = !nonRaster.params.localMasks.layers[idx].inverted;
            }
        }
        const rawlab::DarkroomState before = nonRaster;
        const QString mode = modes[rng.nextInt(3)];
        const int action = rng.nextInt(5);
        if (action == 0) {
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("light.exposure"), rng.nextSigned(0.5)}},
                nonRaster, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(nonRaster.params.localMasks, before.params.localMasks);
            QCOMPARE(nonRaster.params.spotHeal, before.params.spotHeal);
            QCOMPARE(nonRaster.params.geometry, before.params.geometry);
        } else if (action == 1) {
            QJsonArray layers = listedLayers(before);
            const int targetIdx = rng.nextInt(static_cast<int>(layers.size()));
            QJsonObject layer = layers.at(targetIdx).toObject();
            rawlab::LocalMaskStackState expected = before.params.localMasks;
            const int keyKind = rng.nextInt(3);
            if (keyKind == 0) {
                const double v = rng.nextSigned(1.5);
                layer.insert(QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("light.exposure"), v}});
                expected.layers[static_cast<size_t>(targetIdx)].adjustments.exposureEv = static_cast<float>(v);
            } else if (keyKind == 1) {
                const int pct = (rng.nextInt(61) + 20) * (rng.nextInt(2) == 0 ? 1 : -1);
                layer.insert(QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("shadows"), pct}});
                expected.layers[static_cast<size_t>(targetIdx)].adjustments.shadows = static_cast<float>(pct) / 100.0f;
            } else {
                const int temp = rng.nextInt(81) - 40;
                layer.insert(QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("temperature"), temp}});
                layer.remove(QStringLiteral("enabled"));
                layer.remove(QStringLiteral("inverted"));
                layer.remove(QStringLiteral("amount"));
                expected.layers[static_cast<size_t>(targetIdx)].adjustments.temperature = static_cast<float>(temp);
            }
            if (rng.nextInt(2) == 0) {
                layer.remove(QStringLiteral("components"));
                layer.remove(QStringLiteral("enabled"));
                layer.remove(QStringLiteral("inverted"));
                layer.remove(QStringLiteral("amount"));
            }
            if (rng.nextInt(2) == 0) layer.remove(QStringLiteral("name"));
            layers.replace(targetIdx, layer);
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), layers}},
                nonRaster, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(nonRaster.params.localMasks.toJson(), expected.toJson());
        } else if (action == 2) {
            QJsonArray layers = listedLayers(before);
            layers.append(QJsonObject{
                {QStringLiteral("id"), QStringLiteral("tmp")},
                {QStringLiteral("components"), QJsonArray{QJsonObject{{QStringLiteral("kind"), QStringLiteral("linear_gradient")}}}},
                {QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("light.exposure"), -0.5}}}
            });
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), layers}},
                nonRaster, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            for (size_t i = 0; i < before.params.localMasks.layers.size(); ++i) {
                QCOMPARE(nonRaster.params.localMasks.layers[i], before.params.localMasks.layers[i]);
            }
            QJsonArray trimmed = listedLayers(nonRaster);
            trimmed.removeLast();
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), trimmed}},
                nonRaster, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(nonRaster.params.localMasks, before.params.localMasks);
        } else if (action == 3) {
            QJsonArray layers = listedLayers(before);
            rawlab::LocalMaskStackState expected = before.params.localMasks;
            const QJsonValue first = layers.at(0);
            layers.removeAt(0);
            layers.append(first);
            std::rotate(expected.layers.begin(), expected.layers.begin() + 1, expected.layers.end());
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), layers}},
                nonRaster, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(nonRaster.params.localMasks.toJson(), expected.toJson());
        } else {
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("geometry.straighten_degrees"), rng.nextSigned(8.0)}},
                nonRaster, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(nonRaster.params.localMasks, before.params.localMasks);
        }
    }

    // Phase 2 (240 步，含图像蒙版)
    for (int step = 0; step < 240; ++step) {
        if (step % 4 == 0) {
            const int op = rng.nextInt(4);
            const size_t idx = static_cast<size_t>(rng.nextInt(static_cast<int>(state.params.localMasks.layers.size())));
            if (op == 0) {
                state.params.localMasks.layers[idx].adjustments.shadows = static_cast<float>(rng.nextSigned(0.6));
            } else if (op == 1) {
                state.params.localMasks.layers[idx].inverted = !state.params.localMasks.layers[idx].inverted;
            } else if (op == 2) {
                const double midY = 0.25 + static_cast<double>(rng.nextInt(50)) / 100.0;
                state.params.localMasks.layers[idx].adjustments.toneCurve = rawlab::ToneCurveShape::fromJson(QJsonObject{
                    {QStringLiteral("mode"), QStringLiteral("custom")},
                    {QStringLiteral("points"), QJsonArray{
                        QJsonArray{0.0, 0.0},
                        QJsonArray{0.5, midY},
                        QJsonArray{1.0, 1.0}
                    }}
                });
            } else {
                state.params.exposureEv = static_cast<float>(rng.nextSigned(1.5));
            }
        }

        const rawlab::DarkroomState before = state;
        const QString mode = modes[rng.nextInt(3)];
        const int action = rng.nextInt(6);

        if (action == 0) {
            const double expVal = rng.nextSigned(0.5);
            const bool confirmJump = std::abs(expVal - static_cast<double>(before.params.exposureEv)) > 2.0
                || std::abs(static_cast<double>(before.params.shadows) * 100.0) > 55.0;
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("light.exposure"), expVal}},
                state, catalog, mode, QStringLiteral("ui"), confirmJump, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(state.params.localMasks, before.params.localMasks);
            QCOMPARE(state.params.spotHeal, before.params.spotHeal);
            QCOMPARE(state.params.geometry, before.params.geometry);
            QCOMPARE(state.params.lensCorrection, before.params.lensCorrection);
            if (mode != QStringLiteral("replace")) {
                QVERIFY(std::abs(state.params.contrast - before.params.contrast) < 1e-4f);
                QVERIFY(std::abs(state.params.saturation - before.params.saturation) < 1e-4f);
            }
        } else if (action == 1) {
            QJsonArray layers = listedLayers(before);
            const int targetIdx = rng.nextInt(static_cast<int>(layers.size()));
            const double newExp = rng.nextSigned(1.5);
            QJsonObject layer = layers.at(targetIdx).toObject();
            layer.insert(QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("light.exposure"), newExp}});
            if (rng.nextInt(2) == 0) layer.remove(QStringLiteral("name"));
            layers.replace(targetIdx, layer);
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), layers}},
                state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            rawlab::LocalMaskStackState expected = before.params.localMasks;
            expected.layers[static_cast<size_t>(targetIdx)].adjustments.exposureEv = static_cast<float>(newExp);
            QCOMPARE(state.params.localMasks, expected);
            QCOMPARE(state.params.spotHeal, before.params.spotHeal);
            QCOMPARE(state.params.geometry, before.params.geometry);
        } else if (action == 2) {
            QJsonArray layers = listedLayers(before);
            rawlab::LocalMaskStackState expected = before.params.localMasks;
            const int sub = rng.nextInt(3);
            int subjectIdx = 0;
            for (int i = 0; i < static_cast<int>(expected.layers.size()); ++i) {
                if (expected.layers[static_cast<size_t>(i)].id == "subject") { subjectIdx = i; break; }
            }
            if (sub == 0) {
                const double feather = static_cast<double>(rng.nextInt(40));
                QJsonObject layer = layers.at(subjectIdx).toObject();
                QJsonArray comps = layer.value(QStringLiteral("components")).toArray();
                QJsonObject comp = comps.at(0).toObject();
                QJsonObject r = comp.value(QStringLiteral("raster")).toObject();
                r.insert(QStringLiteral("feather"), feather);
                comp.insert(QStringLiteral("raster"), r);
                comps.replace(0, comp);
                layer.insert(QStringLiteral("components"), comps);
                layers.replace(subjectIdx, layer);
                expected.layers[static_cast<size_t>(subjectIdx)].components[0].raster =
                    expected.layers[static_cast<size_t>(subjectIdx)].components[0].raster->feathered(feather);
            } else if (sub == 1) {
                const double opacity = static_cast<double>(20 + rng.nextInt(80));
                QJsonObject layer = layers.at(subjectIdx).toObject();
                QJsonArray comps = layer.value(QStringLiteral("components")).toArray();
                QJsonObject comp = comps.at(1).toObject();
                comp.insert(QStringLiteral("opacity"), opacity);
                comps.replace(1, comp);
                layer.insert(QStringLiteral("components"), comps);
                layers.replace(subjectIdx, layer);
                expected.layers[static_cast<size_t>(subjectIdx)].components[1].opacity = static_cast<float>(opacity);
            } else {
                const QJsonValue first = layers.at(0);
                layers.removeAt(0);
                layers.append(first);
                std::rotate(expected.layers.begin(), expected.layers.begin() + 1, expected.layers.end());
            }
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), layers}},
                state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(state.params.localMasks.toJson(), expected.toJson());
        } else if (action == 3) {
            QJsonArray layers = listedLayers(before);
            const int badKind = rng.nextInt(4);
            QJsonObject req;
            if (badKind == 0) {
                int subjectIdx = 0;
                for (int i = 0; i < static_cast<int>(before.params.localMasks.layers.size()); ++i) {
                    if (before.params.localMasks.layers[static_cast<size_t>(i)].id == "subject") { subjectIdx = i; break; }
                }
                QJsonObject ls = layers.at(subjectIdx).toObject();
                ls.insert(QStringLiteral("id"), QStringLiteral("ghost-layer"));
                layers.replace(subjectIdx, ls);
                req = QJsonObject{{QStringLiteral("local.masks"), layers}, {QStringLiteral("light.exposure"), 0.4}};
            } else if (badKind == 1) {
                int subjectIdx = 0;
                for (int i = 0; i < static_cast<int>(before.params.localMasks.layers.size()); ++i) {
                    if (before.params.localMasks.layers[static_cast<size_t>(i)].id == "subject") { subjectIdx = i; break; }
                }
                QJsonObject l = layers.at(subjectIdx).toObject();
                QJsonArray comps = l.value(QStringLiteral("components")).toArray();
                QJsonObject c1 = comps.at(1).toObject();
                QJsonObject r = c1.value(QStringLiteral("raster")).toObject();
                r.insert(QStringLiteral("rect"), QJsonArray{0, 0, 1, 1});
                c1.insert(QStringLiteral("raster"), r);
                comps.replace(1, c1);
                l.insert(QStringLiteral("components"), comps);
                layers.replace(subjectIdx, l);
                req = QJsonObject{{QStringLiteral("local.masks"), layers}, {QStringLiteral("light.exposure"), 0.4}};
            } else if (badKind == 2) {
                layers.append(QJsonObject{{QStringLiteral("id"), layers.at(0).toObject().value(QStringLiteral("id"))}, {QStringLiteral("components"), QJsonArray{}}});
                req = QJsonObject{{QStringLiteral("local.masks"), layers}};
            } else {
                req = QJsonObject{
                    {QStringLiteral("local.masks"), layers},
                    {QStringLiteral("mask_stack"), QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("z")}, {QStringLiteral("components"), QJsonArray{}}}}},
                    {QStringLiteral("light.contrast"), 5.0}
                };
            }
            QVERIFY_THROWS_EXCEPTION(rawlab::AgentRpcException,
                (void)rawlab::AgentParameterMapper::applyChanges(
                    req, state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w")));
            QVERIFY(state.params == before.params);
        } else if (action == 4) {
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("geometry.straighten_degrees"), rng.nextSigned(10.0)}},
                state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(state.params.localMasks, before.params.localMasks);
            QVERIFY(std::abs(state.params.geometry.cropX - before.params.geometry.cropX) < 1e-6);
            QCOMPARE(state.params.geometry.quarterTurns, before.params.geometry.quarterTurns);
            QCOMPARE(state.params.spotHeal, before.params.spotHeal);
        } else {
            QJsonArray layers = listedLayers(before);
            layers.append(QJsonObject{
                {QStringLiteral("components"), QJsonArray{QJsonObject{{QStringLiteral("kind"), QStringLiteral("radial_gradient")}}}},
                {QStringLiteral("adjustments"), QJsonObject{{QStringLiteral("light.exposure"), 0.2}}}
            });
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), layers}},
                state, catalog, mode, QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(state.params.localMasks.layers.size(), before.params.localMasks.layers.size() + 1u);
            for (size_t i = 0; i < before.params.localMasks.layers.size(); ++i) {
                QCOMPARE(state.params.localMasks.layers[i], before.params.localMasks.layers[i]);
            }
            QVERIFY(!state.params.localMasks.layers.back().id.empty());
            QJsonArray trimmed = listedLayers(state);
            trimmed.removeLast();
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("local.masks"), trimmed}},
                state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(state.params.localMasks, before.params.localMasks);
        }
    }
}

// 不涉及图像蒙版的修改，结果照抄自支持图像蒙版之前的版本：不补 id，也不认写在图层上的形状。
void LocalMasksSpotHealTests::testAgentEditsWithoutImageMasksStayAsTheyWere() {
    const QByteArray radial = R"({"kind":"radial_gradient","op":"add","radial":{"center":{"x":0.2,"y":0.3},"radius_x":0.1,"radius_y":0.1}})";
    const std::pair<QByteArray, QString> table[] = {
        {R"([{"id":"a","components":[)" + radial + R"(],"adjustments":{"exposure_ev":0.5,"contrast":1}}])", QStringLiteral("a[:radial_gradient] 0.5,1")},
        {R"([{"components":[)" + radial + "]}]", QStringLiteral("[:radial_gradient] 0,0")},
        {R"([{"id":"s","kind":"linear","adjustments":{"light.exposure":0.3}}])", QStringLiteral("s[] 0.3,0")},
        {R"([{"id":"a","components":[],"kind":"linear"}])", QStringLiteral("a[] 0,0")},
        {R"([{"id":"a","components":[{"id":"c","kind":"subject"}]}])", QStringLiteral("a[] 0,0")},
        {R"({"layers":[{"id":"a"}]})", QStringLiteral("a[] 0,0")},
        {R"({"layers":"x"})", QString()},
        {"[]", QString()},
        {"null", QStringLiteral("refused")},
    };
    rawlab::CatalogRepository catalog;
    for (const auto& [masks, expected] : table) {
        rawlab::DarkroomState state{};
        state.params.rasterInput = true;
        QStringList stored;
        try {
            const auto result = rawlab::AgentParameterMapper::applyChanges(
                QJsonDocument::fromJson(R"({"light.contrast":2,"local.masks":)" + masks + "}").object(),
                state, catalog, QStringLiteral("diff"), QStringLiteral("ui"), true, true, std::nullopt, QStringLiteral("w"));
            QCOMPARE(result.appliedFields, (QStringList{QStringLiteral("light.contrast"), QStringLiteral("local.masks")}));
            QCOMPARE(result.clampedFields, QStringList{});
            for (const QJsonValue& layer : state.params.localMasks.toJson().value(QStringLiteral("layers")).toArray()) {
                QStringList components;
                for (const QJsonValue& component : layer[QStringLiteral("components")].toArray()) {
                    components << component[QStringLiteral("id")].toString() + QLatin1Char(':') + component[QStringLiteral("kind")].toString();
                }
                const QJsonValue adjustments = layer[QStringLiteral("adjustments")];
                stored << QStringLiteral("%1[%2] %3,%4").arg(layer[QStringLiteral("id")].toString(), components.join(QLatin1Char(' ')))
                              .arg(adjustments[QStringLiteral("exposure_ev")].toDouble()).arg(adjustments[QStringLiteral("contrast")].toDouble());
            }
        } catch (const rawlab::AgentRpcException&) { stored << QStringLiteral("refused"); }
        QCOMPARE(stored.join(QStringLiteral("; ")), expected);
    }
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
    QVERIFY(ctrl.errorMessage().isEmpty());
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
    const QString next = createSyntheticTestPng(w.tmp.filePath(QStringLiteral("photo2.png")));
    const QString last = createSyntheticTestPng(w.tmp.filePath(QStringLiteral("photo3.png")));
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
