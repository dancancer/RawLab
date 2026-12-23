#include <QtTest/QtTest>

#include "Bridge/CatalogModels.h"
#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/LocalTools/LocalMaskTypes.h"
#include "Bridge/LocalTools/SpotHealTypes.h"
#include "Bridge/Rfb1Encoder.h"
#include "Viewport/LocalToolsOverlayItem.h"
#include "sony2fuji_c.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>

#include <cmath>
#include <cstdlib>
#include <memory>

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

QTEST_MAIN(LocalMasksSpotHealTests)
#include "local_masks_spot_heal_tests.moc"
