#include "../Bridge/CatalogModels.h"
#include "../Bridge/CurveColorTypes.h"
#include "../Bridge/DevelopController.h"
#include "../Bridge/DisplayV5RelativeWhiteBalance.h"
#include "../Bridge/EditHistoryLedger.h"
#include "../Bridge/EditStoreBridge.h"
#include "../Bridge/Rfb1Encoder.h"
#include "../Viewport/ColorWheelItem.h"
#include "../Viewport/ToneCurveCanvasItem.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMouseEvent>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <cstdint>
#include <string>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

QImage makeColorfulGradientRaster(int w, int h) {
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        uchar* row = img.scanLine(y);
        const double fy = static_cast<double>(y) / std::max(1, h - 1);
        for (int x = 0; x < w; ++x) {
            const double fx = static_cast<double>(x) / std::max(1, w - 1);
            const QColor c = QColor::fromHsvF(
                static_cast<float>(std::fmod(fx * 0.95, 1.0)),
                static_cast<float>(0.25 + 0.65 * (1.0 - std::abs(fy - 0.5) * 1.4)),
                static_cast<float>(0.15 + 0.78 * fy)
            );
            row[x * 3 + 0] = static_cast<uchar>(c.red());
            row[x * 3 + 1] = static_cast<uchar>(c.green());
            row[x * 3 + 2] = static_cast<uchar>(c.blue());
        }
    }
    return img;
}

double imageMeanAbsDiff(const QImage& a, const QImage& b) {
    if (a.size() != b.size() || a.isNull() || b.isNull()) return -1.0;
    const QImage ra = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage rb = b.convertToFormat(QImage::Format_RGBA8888);
    double sum = 0.0;
    const qsizetype pixels = static_cast<qsizetype>(ra.width()) * static_cast<qsizetype>(ra.height());
    for (int row = 0; row < ra.height(); ++row) {
        const uchar* pa = ra.constScanLine(row);
        const uchar* pb = rb.constScanLine(row);
        for (int col = 0; col < ra.width(); ++col) {
            const int base = col * 4;
            sum += std::abs(static_cast<int>(pa[base]) - static_cast<int>(pb[base]));
            sum += std::abs(static_cast<int>(pa[base + 1]) - static_cast<int>(pb[base + 1]));
            sum += std::abs(static_cast<int>(pa[base + 2]) - static_cast<int>(pb[base + 2]));
        }
    }
    return pixels > 0 ? sum / (static_cast<double>(pixels) * 3.0) : 0.0;
}

bool readLe32(const std::vector<uint8_t>& buf, size_t off, uint32_t& out) {
    if (off + 4u > buf.size()) return false;
    out = static_cast<uint32_t>(buf[off]) |
          (static_cast<uint32_t>(buf[off + 1u]) << 8u) |
          (static_cast<uint32_t>(buf[off + 2u]) << 16u) |
          (static_cast<uint32_t>(buf[off + 3u]) << 24u);
    return true;
}

bool rfb1FindTag(const std::vector<uint8_t>& buf, uint16_t targetTag, uint32_t* outU32 = nullptr) {
    if (buf.size() < rawlab::kRfb1FrameHeaderBytes) return false;
    size_t pos = rawlab::kRfb1FrameHeaderBytes;
    while (pos + rawlab::kRfb1RecordHeaderBytes <= buf.size()) {
        const uint16_t tag = static_cast<uint16_t>(buf[pos] | (buf[pos + 1u] << 8u));
        uint32_t len = 0u;
        if (!readLe32(buf, pos + 4u, len)) return false;
        pos += rawlab::kRfb1RecordHeaderBytes;
        if (pos + len > buf.size()) return false;
        if (tag == targetTag) {
            if (outU32 != nullptr && len == 4u) {
                (void)readLe32(buf, pos, *outU32);
            }
            return true;
        }
        pos += len;
    }
    return false;
}

QQuickItem* findQuickItemByObjectName(QQuickItem* root, const QString& name) {
    if (!root) return nullptr;
    if (root->objectName() == name) return root;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* found = findQuickItemByObjectName(child, name)) {
            return found;
        }
    }
    return nullptr;
}

bool waitSettled(rawlab::DevelopController& ctrl, int timeoutMs = 8000) {
    const uint64_t target = ctrl.currentParamEpoch();
    return QTest::qWaitFor([&] {
        return !ctrl.busy() && ctrl.settledEpoch() >= target && ctrl.latestFrame() != nullptr;
    }, timeoutMs);
}

}  // namespace

class HistoryCurveColorTests : public QObject {
    Q_OBJECT

private slots:
    void testToneCurveCAbiSampling();
    void testRfb1RecipeParityAndPixelRender();
    void testMasterRecipeCurveHslGradingLifecycle();
    void testEditsDbRoundTripAndCliInterop();
    void testUndoRedoMultiStepAndGestureCoalescing();
    void testAStepThatChangesNothingLeavesTheHistoryAlone_data();
    void testAStepThatChangesNothingLeavesTheHistoryAlone();
    void testQmlUiInstantiationAndUndoBindings();
    void testDisplayV5RelativeWhiteBalanceUiController();
};

void HistoryCurveColorTests::testToneCurveCAbiSampling() {
    rawlab::ToneCurveState tc{};
    const auto idSamples = rawlab::sampleToneCurvePolyline(tc, rawlab::ToneCurveChannel::Rgb, 257);
    QCOMPARE(static_cast<int>(idSamples.size()), 257);
    for (const auto& pt : idSamples) {
        QVERIFY(std::abs(pt.x - pt.y) < 1e-6);
    }

    // Custom S-curve with unpinned free endpoints
    int idx = -1;
    tc.master = rawlab::ToneCurveShape::identityCustom();
    tc.master = tc.master.moving(0, 0.05, 0.08);
    tc.master = tc.master.moving(1, 0.94, 0.91);
    tc.master = tc.master.inserting(0.25, 0.18, &idx);
    QVERIFY(idx == 1);
    tc.master = tc.master.inserting(0.75, 0.84, &idx);
    QVERIFY(tc.master.isValid());
    QVERIFY(tc.hasFreeEndpointX());
    QVERIFY(tc.hasV2Extensions());

    const auto customSamples = rawlab::sampleToneCurvePolyline(tc, rawlab::ToneCurveChannel::Rgb, 257);
    QCOMPARE(static_cast<int>(customSamples.size()), 257);
    QVERIFY(customSamples.front().y >= 0.075 && customSamples.front().y <= 0.085);
    QVERIFY(customSamples.back().y >= 0.905 && customSamples.back().y <= 0.915);
    for (size_t i = 1; i < customSamples.size(); ++i) {
        QVERIFY(customSamples[i].y + 1e-9 >= customSamples[i - 1].y);
    }

    // Parametric curve shifts RGB Master polyline but NOT Red channel-only polyline
    rawlab::ToneCurveState paramOnly{};
    paramOnly.parametric.highlights = 60.0f;
    paramOnly.parametric.shadows = -45.0f;
    const auto rgbParam = rawlab::sampleToneCurvePolyline(paramOnly, rawlab::ToneCurveChannel::Rgb, 65);
    const auto redOnly = rawlab::sampleToneCurvePolyline(paramOnly, rawlab::ToneCurveChannel::Red, 65);
    double maxRgbDelta = 0.0;
    double maxRedDelta = 0.0;
    for (size_t i = 0; i < rgbParam.size(); ++i) {
        maxRgbDelta = std::max(maxRgbDelta, std::abs(rgbParam[i].y - rgbParam[i].x));
        maxRedDelta = std::max(maxRedDelta, std::abs(redOnly[i].y - redOnly[i].x));
    }
    QVERIFY(maxRgbDelta > 0.02);
    QVERIFY(maxRedDelta < 1e-6);

    // IEEE-754 boundary pairs (e.g. 0.28 + 0.02 = 0.30000000000000004 > 0.30) must satisfy zero-epsilon validation
    const std::pair<double, double> edgePairs[] = {{0.28, 0.30}, {0.40, 0.42}, {0.68, 0.70}};
    rawlab::CatalogRepository catalog;
    for (const auto& [lo, hi] : edgePairs) {
        rawlab::ToneCurveParametricState ps{};
        if (hi <= 0.75 && lo <= 0.45) {
            ps.splitShadow = static_cast<float>(lo);
            ps.splitMidtone = static_cast<float>(hi);
            ps.splitHighlight = 0.75f;
        } else {
            ps.splitShadow = 0.25f;
            ps.splitMidtone = static_cast<float>(lo);
            ps.splitHighlight = static_cast<float>(hi);
        }
        const rawlab::ToneCurveParametricState norm = ps.normalized();
        const QJsonObject j = norm.toJson();
        QVERIFY(j.value(QStringLiteral("split_shadow")).toDouble() + 0.02 <= j.value(QStringLiteral("split_midtone")).toDouble());
        QVERIFY(j.value(QStringLiteral("split_midtone")).toDouble() + 0.02 <= j.value(QStringLiteral("split_highlight")).toDouble());
        rawlab::DarkroomState ds{};
        ds.params.toneCurve.parametric = norm;
        rawlab::ExportOptions expOpts{};
        expOpts.outputPath = QStringLiteral("/tmp/split_out.jpg");
        const std::string recipeJson = rawlab::buildCanonicalEditStateJson(ds, catalog, true, QStringLiteral("/tmp/split.png"), &expOpts);
        sony2fuji_blob errBlob{};
        const sony2fuji_status vst = sony2fuji_edit_recipe_validate_json(recipeJson.c_str(), &errBlob);
        const QString errStr = (errBlob.data && errBlob.size_bytes > 0)
            ? QString::fromUtf8(static_cast<const char*>(errBlob.data), static_cast<qsizetype>(errBlob.size_bytes))
            : QString();
        sony2fuji_release_blob(&errBlob);
        QVERIFY2(vst == SONY2FUJI_STATUS_OK, qPrintable(errStr));
    }
}

void HistoryCurveColorTests::testRfb1RecipeParityAndPixelRender() {
    // 1. Hue wrap guard (< 360.0 even after 4-decimal rounding)
    rawlab::ColorGradingWheelState w{};
    w.hue = 360.0f;
    w.saturation = 40.0f;
    QCOMPARE(w.normalized().hue, 0.0f);
    w.hue = 359.99999f;
    QCOMPARE(w.normalized().hue, 0.0f);

    // 2. Schema version floors & Custom Master curve forcing sCurve == 0
    rawlab::SdrDevelopParams p{};
    p.sCurve = 0.45f;
    p.toneCurve.master = rawlab::ToneCurveShape::identityCustom().inserting(0.5, 0.65);
    p.toneCurve.applyToLuminosity = true;
    const auto snapV17 = rawlab::encodeFullSnapshot(p);
    uint32_t schemaVer = 0u;
    QVERIFY(rfb1FindTag(snapV17, static_cast<uint16_t>(rawlab::Rfb1Tag::SchemaVersion), &schemaVer));
    QVERIFY(schemaVer >= 17u);
    QVERIFY(rfb1FindTag(snapV17, static_cast<uint16_t>(rawlab::Rfb1Tag::ToneCurveMaster)));
    QVERIFY(rfb1FindTag(snapV17, static_cast<uint16_t>(rawlab::Rfb1Tag::HslAll)));

    p.toneCurve.master = p.toneCurve.master.moving(0, 0.04, 0.02);
    const auto snapV18 = rawlab::encodeFullSnapshot(p);
    QVERIFY(rfb1FindTag(snapV18, static_cast<uint16_t>(rawlab::Rfb1Tag::SchemaVersion), &schemaVer));
    QVERIFY(schemaVer >= 18u);

    // Canonical JSON must also force s_curve == 0 when master curve is custom
    rawlab::DarkroomState ds{};
    ds.params = p;
    ds.params.colorGrading.shadows = {215.0f, 35.0f, -10.0f};
    ds.params.colorGrading.highlights = {42.0f, 28.0f, 8.0f};
    ds.params.colorGrading.global = {180.0f, 12.0f, 5.0f};
    ds.params.colorGrading.blending = 68.0f;
    ds.params.colorGrading.balance = 15.0f;
    ds.params.hsl.hue[0] = 22.0f;
    ds.params.hsl.saturation[3] = -35.0f;
    ds.params.hsl.lightness[5] = 28.0f;
    rawlab::CatalogRepository catalog;
    const std::string jsonStr = rawlab::buildCanonicalEditStateJson(ds, catalog, true, QStringLiteral("/tmp/test.png"));
    const QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(jsonStr)).object();
    QVERIFY(root.value(QStringLiteral("schema_version")).toInt() >= 18);
    const QJsonObject edits = root.value(QStringLiteral("edits")).toObject();
    QCOMPARE(edits.value(QStringLiteral("tone")).toObject().value(QStringLiteral("s_curve")).toDouble(-1.0), 0.0);
    QVERIFY(edits.contains(QStringLiteral("color_grading")));
    QVERIFY(edits.contains(QStringLiteral("hsl")));

    // 3. Live render & pixel difference + export on a real synthetic colorful raster
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString photoPath = tmp.filePath(QStringLiteral("gradient.png"));
    QVERIFY(makeColorfulGradientRaster(160, 120).save(photoPath, "PNG"));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.openFile(photoPath);
    QVERIFY(waitSettled(ctrl));
    const QImage neutralImg = ctrl.latestFrame()->image;

    // Apply legacy sCurve first, then switch to Custom Master curve + Red channel + Parametric + HSL + Grading
    ctrl.setSCurve(0.35, false);
    QVERIFY(waitSettled(ctrl));
    const int inserted = ctrl.insertToneCurvePoint(0, 0.5, 0.68, false);
    QVERIFY(inserted == 1);
    QCOMPARE(ctrl.sCurve(), 0.0);
    QVERIFY(ctrl.toneCurveMasterCustom());
    QVERIFY(waitSettled(ctrl));
    const QImage curveImg = ctrl.latestFrame()->image;
    QVERIFY(imageMeanAbsDiff(neutralImg, curveImg) > 2.5);

    // Switch Master back to Legacy and set nonzero sCurve via incremental RFB1 patch (must succeed without conflict!)
    ctrl.setToneCurveChannelMode(0, false);
    ctrl.setSCurve(0.25, false);
    QVERIFY(waitSettled(ctrl));
    QVERIFY(ctrl.errorMessage().isEmpty());

    // Now test combined Custom curve + Red channel + Parametric + HSL + 3-way Grading + JPEG export
    ctrl.insertToneCurvePoint(0, 0.35, 0.25, false);
    ctrl.insertToneCurvePoint(1, 0.5, 0.62, false);
    ctrl.setParametricHighlights(35.0, false);
    ctrl.setHslValue(0, 0, 40.0, false);
    ctrl.setHslValue(1, 3, -50.0, false);
    ctrl.setHslValue(2, 5, 35.0, false);
    ctrl.setGradingWheel(0, 220.0, 45.0, false);
    ctrl.setGradingWheel(2, 38.0, 42.0, false);
    ctrl.setGradingWheelLuminance(2, 12.0, false);
    ctrl.setGradingBlending(70.0, false);
    ctrl.setGradingBalance(18.0, false);
    QVERIFY(waitSettled(ctrl));
    QVERIFY(ctrl.errorMessage().isEmpty());
    QVERIFY(imageMeanAbsDiff(neutralImg, ctrl.latestFrame()->image) > 5.0);

    QSignalSpy exportSpy(&ctrl, &rawlab::DevelopController::exportFinished);
    const QString outJpg = tmp.filePath(QStringLiteral("out.jpg"));
    ctrl.startExport(outJpg, 0, 0, 92, 0, 0, 0, false, false);
    QVERIFY(exportSpy.wait(10000));
    QCOMPARE(exportSpy.at(0).at(0).toBool(), true);
    QVERIFY(QFileInfo::exists(outJpg));
}

void HistoryCurveColorTests::testMasterRecipeCurveHslGradingLifecycle() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString photoPath = tmp.filePath(QStringLiteral("recipe_sample.png"));
    QVERIFY(makeColorfulGradientRaster(120, 90).save(photoPath, "PNG"));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl.setAutoSaveTimerEnabled(false);
    const auto& recipes = ctrl.catalog().masterRecipes();
    QVERIFY(!recipes.empty());

    // Find a v4+ recipe that defines curve, grading, or hsl
    QString recipeId;
    for (const auto& r : recipes) {
        if (r.settingsVersion >= 4 &&
            (r.rawRecipe.value(QStringLiteral("curve")).isObject() ||
             r.rawRecipe.value(QStringLiteral("hsl")).isObject() ||
             r.rawRecipe.value(QStringLiteral("grading")).isObject())) {
            recipeId = r.id;
            break;
        }
    }
    QVERIFY(!recipeId.isEmpty());

    ctrl.openFile(photoPath);
    QVERIFY(waitSettled(ctrl));
    ctrl.applyMasterRecipe(recipeId);
    QVERIFY(waitSettled(ctrl));
    QVERIFY(ctrl.errorMessage().isEmpty());
    const bool hadCurve = ctrl.toneCurveModified();
    const bool hadHsl = ctrl.hslModified();
    const bool hadGrading = ctrl.colorGradingModified();
    QVERIFY(hadCurve || hadHsl || hadGrading);

    // Master Recipe strength adjustment must record in Undo/Redo stack
    const int beforeStrengthUndo = ctrl.undoCount();
    ctrl.setLookStrength(0.60, false);
    QCOMPARE(ctrl.undoCount(), beforeStrengthUndo + 1);
    QVERIFY(std::abs(ctrl.lookStrength() - 0.60) < 1e-4);
    ctrl.undo();
    QVERIFY(std::abs(ctrl.lookStrength() - 1.0) < 1e-4);
    ctrl.redo();
    QVERIFY(std::abs(ctrl.lookStrength() - 0.60) < 1e-4);

    // User explicitly resets HSL & Curve on top of Master Recipe -> must persist across reload without re-injecting recipe defaults
    ctrl.resetHslAll();
    ctrl.resetToneCurveAll();
    ctrl.resetColorGrading();
    QVERIFY(!ctrl.hslModified());
    QVERIFY(!ctrl.toneCurveModified());
    QVERIFY(!ctrl.colorGradingModified());
    QVERIFY(ctrl.flushPendingSave());

    rawlab::DevelopController reloaded;
    reloaded.setDataDir(tmp.filePath(QStringLiteral("data")));
    reloaded.setAutoSaveTimerEnabled(false);
    reloaded.openFile(photoPath);
    QVERIFY(waitSettled(reloaded));
    QCOMPARE(reloaded.lookKind(), QStringLiteral("recipe"));
    QCOMPARE(reloaded.lookId(), recipeId);
    QVERIFY(!reloaded.hslModified());
    QVERIFY(!reloaded.toneCurveModified());
    QVERIFY(!reloaded.colorGradingModified());

    // Switching to neutral clears recipe state
    reloaded.setNeutralLook();
    QVERIFY(waitSettled(reloaded));
    QCOMPARE(reloaded.lookKind(), QStringLiteral("neutral"));
}

void HistoryCurveColorTests::testEditsDbRoundTripAndCliInterop() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    const QString photoPath = tmp.filePath(QStringLiteral("persist.png"));
    QVERIFY(makeColorfulGradientRaster(100, 80).save(photoPath, "PNG"));

    rawlab::CatalogRepository catalog;
    rawlab::EditStoreBridge bridge;
    bridge.setDataDir(dataDir);

    rawlab::DarkroomState st{};
    st.params.toneCurve.master = rawlab::ToneCurveShape::identityCustom().moving(0, 0.03, 0.04).inserting(0.45, 0.58);
    st.params.toneCurve.blue = rawlab::ToneCurveShape::identityCustom().inserting(0.6, 0.72);
    st.params.toneCurve.applyToLuminosity = true;
    st.params.toneCurve.parametric.highlights = -25.0f;
    st.params.toneCurve.parametric.shadows = 30.0f;
    st.params.toneCurve.parametric.splitShadow = 0.22f;
    st.params.hsl.hue = {10.0f, -15.0f, 5.0f, 20.0f, -8.0f, 12.0f, -4.0f, 18.0f};
    st.params.hsl.saturation[2] = 44.0f;
    st.params.hsl.lightness[5] = -22.0f;
    st.params.colorGrading.shadows = {210.0f, 32.0f, -12.0f};
    st.params.colorGrading.midtones = {35.0f, 14.0f, 4.0f};
    st.params.colorGrading.highlights = {50.0f, 26.0f, 9.0f};
    st.params.colorGrading.global = {175.0f, 8.0f, -3.0f};
    st.params.colorGrading.blending = 64.0f;
    st.params.colorGrading.balance = -20.0f;
    // Orthogonal unknown field that must survive Read-Modify-Merge untouched
    st.preservedSettings.insert(QStringLiteral("cameraCalibration"), QJsonObject{{QStringLiteral("enabled"), true}});

    QString err;
    QVERIFY2(bridge.savePhotoEdit(photoPath, st, true, &err), qPrintable(err));

    rawlab::DarkroomState loaded{};
    QVERIFY(bridge.loadPhotoEdit(photoPath, catalog, loaded, &err));
    QCOMPARE(loaded.params.toneCurve, st.params.toneCurve.normalized());
    QCOMPARE(loaded.params.hsl, st.params.hsl.normalized());
    QCOMPARE(loaded.params.colorGrading, st.params.colorGrading.normalized());
    QCOMPARE(loaded.params.sCurve, 0.0f);
    QVERIFY(loaded.preservedSettings.value(QStringLiteral("cameraCalibration")).toObject().value(QStringLiteral("enabled")).toBool());

    // Unconditional validation: canonical recipe JSON + native SQLite store readback
    rawlab::ExportOptions expOpts{};
    expOpts.outputPath = tmp.filePath(QStringLiteral("validated_out.jpg"));
    const std::string loadedRecipeJson = rawlab::buildCanonicalEditStateJson(loaded, catalog, true, photoPath, &expOpts);
    sony2fuji_blob errBlob{};
    const sony2fuji_status valSt = sony2fuji_edit_recipe_validate_json(loadedRecipeJson.c_str(), &errBlob);
    const QString valErr = (errBlob.data && errBlob.size_bytes > 0)
        ? QString::fromUtf8(static_cast<const char*>(errBlob.data), static_cast<qsizetype>(errBlob.size_bytes))
        : QString();
    sony2fuji_release_blob(&errBlob);
    QVERIFY2(valSt == SONY2FUJI_STATUS_OK, qPrintable(valErr));

    sony2fuji_store* nativeStore = nullptr;
    const QByteArray dirUtf8 = dataDir.toUtf8();
    QCOMPARE(sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &nativeStore), SONY2FUJI_STATUS_OK);
    QVERIFY(nativeStore != nullptr);
    sony2fuji_blob listBlob{};
    QCOMPARE(sony2fuji_edits_list(nativeStore, &listBlob), SONY2FUJI_STATUS_OK);
    const QJsonObject listObj = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(listBlob.data), static_cast<qsizetype>(listBlob.size_bytes))
    ).object();
    sony2fuji_release_blob(&listBlob);
    QCOMPARE(listObj.value(QStringLiteral("unusable")).toArray().size(), 0);
    QVERIFY(!listObj.value(QStringLiteral("keys")).toArray().isEmpty());
    const QByteArray storedKey = listObj.value(QStringLiteral("keys")).toArray().first().toString().toUtf8();
    int32_t foundNative = 0;
    sony2fuji_blob recBlob{};
    QCOMPARE(sony2fuji_edits_get(nativeStore, storedKey.constData(), 0, &foundNative, &recBlob), SONY2FUJI_STATUS_OK);
    QCOMPARE(foundNative, 1);
    const QJsonObject recObj = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(recBlob.data), static_cast<qsizetype>(recBlob.size_bytes))
    ).object();
    sony2fuji_release_blob(&recBlob);
    sony2fuji_store_close(nativeStore);
    const QJsonObject storedSettings = recObj.value(QStringLiteral("state")).toObject().value(QStringLiteral("settings")).toObject();
    QVERIFY(storedSettings.value(QStringLiteral("toneCurveConfig")).isObject());
    QVERIFY(storedSettings.value(QStringLiteral("colorGrading")).isObject());
    QVERIFY(storedSettings.value(QStringLiteral("hsl")).isObject());
    QCOMPARE(storedSettings.value(QStringLiteral("toneCurve")).toDouble(-1.0), 0.0);
}

void HistoryCurveColorTests::testUndoRedoMultiStepAndGestureCoalescing() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    const QString photoA = tmp.filePath(QStringLiteral("a.png"));
    const QString photoB = tmp.filePath(QStringLiteral("b.png"));
    QVERIFY(makeColorfulGradientRaster(80, 60).save(photoA, "PNG"));
    QVERIFY(makeColorfulGradientRaster(80, 60).save(photoB, "PNG"));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(dataDir);
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.openFile(photoA);
    QVERIFY(waitSettled(ctrl));
    QVERIFY(!ctrl.canUndo());
    QVERIFY(!ctrl.canRedo());

    // 1. 20 interactive drag ticks + final release tick => EXACTLY 1 undo step
    for (int i = 1; i <= 20; ++i) {
        ctrl.setExposureEv(static_cast<double>(i) * 0.05, true);
    }
    ctrl.setExposureEv(1.0, false);  // release at same final value
    QCOMPARE(ctrl.undoCount(), 1);
    QCOMPARE(ctrl.redoCount(), 0);
    QVERIFY(std::abs(ctrl.exposureEv() - 1.0) < 1e-4);

    // 2. Second drag on same slider after release => 2nd undo step!
    ctrl.setExposureEv(1.25, true);
    ctrl.setExposureEv(1.50, false);
    QCOMPARE(ctrl.undoCount(), 2);

    // 3. Tone Curve insert + live drag => 1 coalesced undo step
    const int ptIdx = ctrl.insertToneCurvePoint(0, 0.5, 0.55, true);
    QVERIFY(ptIdx == 1);
    ctrl.moveToneCurvePoint(0, ptIdx, 0.48, 0.62, true);
    ctrl.moveToneCurvePoint(0, ptIdx, 0.46, 0.68, false);
    QCOMPARE(ctrl.undoCount(), 3);

    // 4. HSL + Color Grading wheel drag (coalesced) + Reset All
    ctrl.setHslValue(1, 0, 35.0, false);
    QCOMPARE(ctrl.undoCount(), 4);
    ctrl.setGradingWheel(0, 200.0, 20.0, true);
    ctrl.setGradingWheel(0, 210.0, 35.0, true);
    ctrl.setGradingWheel(0, 215.0, 40.0, false);
    QCOMPARE(ctrl.undoCount(), 5);
    ctrl.resetAdjustments();
    QCOMPARE(ctrl.undoCount(), 6);
    QCOMPARE(ctrl.exposureEv(), 0.0);
    QVERIFY(!ctrl.toneCurveModified());
    QVERIFY(!ctrl.hslModified());
    QVERIFY(!ctrl.colorGradingModified());

    // Unwind all 6 steps via undo()
    ctrl.undo();  // restore before Reset All
    QVERIFY(std::abs(ctrl.exposureEv() - 1.50) < 1e-4);
    QVERIFY(ctrl.toneCurveModified());
    QVERIFY(ctrl.hslModified());
    QVERIFY(ctrl.colorGradingModified());
    QCOMPARE(ctrl.redoCount(), 1);

    ctrl.undo();  // undo grading wheel drag in 1 step
    QVERIFY(!ctrl.colorGradingModified());
    ctrl.undo();  // undo HSL
    QVERIFY(!ctrl.hslModified());
    ctrl.undo();  // undo curve insert+drag in 1 step
    QVERIFY(!ctrl.toneCurveModified());
    ctrl.undo();  // undo 2nd exposure drag
    QVERIFY(std::abs(ctrl.exposureEv() - 1.0) < 1e-4);
    ctrl.undo();  // undo 1st exposure drag
    QVERIFY(std::abs(ctrl.exposureEv() - 0.0) < 1e-4);
    QCOMPARE(ctrl.undoCount(), 0);
    QCOMPARE(ctrl.redoCount(), 6);

    // Redo 2 steps, then apply a new edit -> clears redo stack
    ctrl.redo();
    QVERIFY(std::abs(ctrl.exposureEv() - 1.0) < 1e-4);
    ctrl.redo();
    QVERIFY(std::abs(ctrl.exposureEv() - 1.5) < 1e-4);
    ctrl.setContrast(0.2, false);
    QCOMPARE(ctrl.redoCount(), 0);
    QCOMPARE(ctrl.undoCount(), 3);

    // Bounded capacity (100 steps max)
    for (int i = 0; i < 115; ++i) {
        ctrl.setExposureEv(static_cast<double>(i % 40) * 0.05 - 1.0, false);
    }
    QCOMPARE(ctrl.undoCount(), static_cast<int>(rawlab::EditHistoryLedger::kMaxSteps));

    // Photo switch clears history cleanly
    ctrl.openFile(photoB);
    QVERIFY(waitSettled(ctrl));
    QCOMPARE(ctrl.undoCount(), 0);
    QCOMPARE(ctrl.redoCount(), 0);

    // Raster relative WB edits must record in Undo/Redo and reset via resetAdjustments()
    ctrl.setWbTempKelvin(7400.0, false);
    QCOMPARE(ctrl.undoCount(), 1);
    QVERIFY(ctrl.hasModifiedAdjustments());
    QVERIFY(std::abs(ctrl.wbTempKelvin() - 7400.0) < 1e-2);
    ctrl.resetAdjustments();
    QCOMPARE(ctrl.undoCount(), 2);
    QVERIFY(std::abs(ctrl.wbTempKelvin() - 6500.0) < 1e-2);
    ctrl.undo();
    QVERIFY(std::abs(ctrl.wbTempKelvin() - 7400.0) < 1e-2);
    ctrl.undo();
    QVERIFY(std::abs(ctrl.wbTempKelvin() - 6500.0) < 1e-2);

    // Net-zero active drag followed by mid-drag undo() must undo the real prior step (no phantom no-op)
    ctrl.setExposureEv(0.4, false);
    QCOMPARE(ctrl.undoCount(), 1);
    ctrl.setContrast(0.3, true);
    ctrl.setContrast(0.0, true);  // back to start without release
    ctrl.undo();                  // must prune net-zero contrast drag and undo exposure=0.4!
    QCOMPARE(ctrl.exposureEv(), 0.0);
    QCOMPARE(ctrl.undoCount(), 0);
    QCOMPARE(ctrl.redoCount(), 1);

    // Net-zero active drag followed by switching to another control without release must prune phantom entry
    ctrl.setContrast(0.25, true);
    ctrl.setContrast(0.0, true);  // back to start without release
    ctrl.setHighlights(0.30, false);
    QCOMPARE(ctrl.undoCount(), 1);
    ctrl.undo();
    QCOMPARE(ctrl.highlights(), 0.0);
    QCOMPARE(ctrl.undoCount(), 0);

    // External hot-reload clears history cleanly
    ctrl.setExposureEv(0.75, false);
    QVERIFY(ctrl.flushPendingSave());
    QCOMPARE(ctrl.undoCount(), 1);
    rawlab::EditStoreBridge extBridge;
    extBridge.setDataDir(dataDir);
    rawlab::DarkroomState extState{};
    extState.params.exposureEv = -0.6f;
    QVERIFY(extBridge.savePhotoEdit(photoB, extState, true));
    ctrl.checkExternalStoreNow();
    QVERIFY(QTest::qWaitFor([&] { return std::abs(ctrl.exposureEv() + 0.6) < 1e-3; }, 3000));
    QCOMPARE(ctrl.undoCount(), 0);
    QCOMPARE(ctrl.redoCount(), 0);
}

void HistoryCurveColorTests::testAStepThatChangesNothingLeavesTheHistoryAlone_data() {
    QTest::addColumn<QString>("end");
    QTest::addColumn<int>("undone");
    for (const char* end : {"cancelled", "released", "committed", "replaced"}) {
        QTest::addRow("%s, full history", end) << QString::fromLatin1(end) << 0;
        QTest::addRow("%s, steps to redo", end) << QString::fromLatin1(end) << 3;
    }
}

// 记步骤要给历史腾位置：满 100 步时丢最早一步，还会清掉重做。放弃或最后没有改动的步骤，要把这些都还回来。
void HistoryCurveColorTests::testAStepThatChangesNothingLeavesTheHistoryAlone() {
    QFETCH(QString, end);
    QFETCH(int, undone);
    constexpr int kSteps = static_cast<int>(rawlab::EditHistoryLedger::kMaxSteps);
    const QString key = QStringLiteral("light.contrast");
    const auto ev = [](int step) { return static_cast<float>(step) * 0.05f; };
    rawlab::EditHistoryLedger ledger;
    rawlab::DarkroomState state{};
    for (int i = 1; i <= kSteps; ++i) {
        ledger.recordBeforeMutation(state, {}, {}, false);
        state.params.exposureEv = ev(i);
        ledger.finalizeMutation(state);
    }
    for (int i = 0; i < undone; ++i) QVERIFY(ledger.undo(state));

    ledger.recordBeforeMutation(state, {}, key, true);
    state.params.contrast = 0.5f;
    ledger.finalizeMutation(state);
    if (end == QStringLiteral("cancelled")) {
        QVERIFY(ledger.cancelGesture(state));
    } else {
        state.params.contrast = 0.0f;
        if (end == QStringLiteral("released")) {
            QVERIFY(ledger.endGesture(key, state));
        } else {
            // 松手时才落回原值，或者没松手就去改了别的参数又没改动。
            ledger.recordBeforeMutation(state, {}, end == QStringLiteral("committed") ? key : QStringLiteral("light.shadows"), false);
            ledger.finalizeMutation(state);
        }
    }

    QCOMPARE(state.params.contrast, 0.0f);
    QCOMPARE(ledger.undoCount(), kSteps - undone);
    QCOMPARE(ledger.redoCount(), undone);
    for (int i = kSteps - undone + 1; i <= kSteps; ++i) {
        QVERIFY(ledger.redo(state));
        QCOMPARE(state.params.exposureEv, ev(i));
    }
    for (int i = kSteps - 1; i >= 0; --i) {
        QVERIFY(ledger.undo(state));
        QCOMPARE(state.params.exposureEv, ev(i));
    }
    QVERIFY(!ledger.canUndo());
}

void HistoryCurveColorTests::testQmlUiInstantiationAndUndoBindings() {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QQmlApplicationEngine engine;
    QList<QQmlError> warnings;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine, [&](const QList<QQmlError>& errs) {
        warnings.append(errs);
    });
    engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
    QVERIFY2(!engine.rootObjects().isEmpty(), "Failed to load Main.qml");
    for (const QQmlError& e : warnings) {
        qWarning() << "QML warning:" << e.toString();
    }
    QVERIFY2(warnings.isEmpty(), "Unexpected QML warnings while loading Main.qml");

    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
    QVERIFY(win != nullptr);
    auto* ctrl = win->property("controller").value<rawlab::DevelopController*>();
    QVERIFY(ctrl != nullptr);

    QVERIFY(win->findChild<QObject*>(QStringLiteral("undoToolbarButton")) != nullptr);
    QVERIFY(win->findChild<QObject*>(QStringLiteral("redoToolbarButton")) != nullptr);
    QVERIFY(win->findChild<QObject*>(QStringLiteral("toneCurveCard")) != nullptr);
    QVERIFY(win->findChild<QObject*>(QStringLiteral("toneCurveCanvas")) != nullptr);
    QVERIFY(win->findChild<QObject*>(QStringLiteral("hslMixerCard")) != nullptr);
    QVERIFY(win->findChild<QObject*>(QStringLiteral("colorGradingCard")) != nullptr);

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString photoPath = tmp.filePath(QStringLiteral("qml_test.png"));
    QVERIFY(makeColorfulGradientRaster(96, 64).save(photoPath, "PNG"));
    ctrl->setDataDir(tmp.filePath(QStringLiteral("data")));
    ctrl->setAutoSaveTimerEnabled(false);
    ctrl->openFile(photoPath);
    QVERIFY(waitSettled(*ctrl));

    auto* undoBtn = win->findChild<QQuickItem*>(QStringLiteral("undoToolbarButton"));
    auto* redoBtn = win->findChild<QQuickItem*>(QStringLiteral("redoToolbarButton"));
    auto* lumSwitch = win->findChild<QQuickItem*>(QStringLiteral("curveLuminositySwitch"));
    QVERIFY(undoBtn != nullptr && redoBtn != nullptr && lumSwitch != nullptr);
    QCOMPARE(undoBtn->isEnabled(), false);
    QCOMPARE(redoBtn->isEnabled(), false);

    ctrl->setToneCurveApplyToLuminosity(true);
    QCOMPARE(undoBtn->isEnabled(), true);
    QCOMPARE(lumSwitch->property("checked").toBool(), true);

    ctrl->undo();
    QCOMPARE(lumSwitch->property("checked").toBool(), false);
    QCOMPARE(redoBtn->isEnabled(), true);

    ctrl->redo();
    QCOMPARE(lumSwitch->property("checked").toBool(), true);

    // Real multi-tick mouse drag on ToneCurveCanvasItem (insert+drag, existing point drag, and mid-drag Undo)
    auto* curveCanvas = win->findChild<rawlab::ToneCurveCanvasItem*>(QStringLiteral("toneCurveCanvas"));
    QVERIFY(curveCanvas != nullptr);
    QVERIFY(curveCanvas->width() > 60.0 && curveCanvas->height() > 60.0);
    auto canvasPt = [&](double nx, double ny) {
        const qreal pad = 10.0;
        const qreal w = curveCanvas->width() - 2.0 * pad;
        const qreal h = curveCanvas->height() - 2.0 * pad;
        return QPointF(pad + nx * w, pad + (1.0 - ny) * h);
    };
    auto sendCanvasMouse = [&](QEvent::Type type, const QPointF& localPos, Qt::MouseButton btn, Qt::MouseButtons btns) {
        QMouseEvent ev(type, localPos, localPos, btn, btns, Qt::NoModifier);
        QCoreApplication::sendEvent(curveCanvas, &ev);
    };

    const int undoBeforeInsertDrag = ctrl->undoCount();
    sendCanvasMouse(QEvent::MouseButtonPress, canvasPt(0.50, 0.50), Qt::LeftButton, Qt::LeftButton);
    sendCanvasMouse(QEvent::MouseMove, canvasPt(0.48, 0.60), Qt::NoButton, Qt::LeftButton);
    sendCanvasMouse(QEvent::MouseMove, canvasPt(0.45, 0.70), Qt::NoButton, Qt::LeftButton);
    sendCanvasMouse(QEvent::MouseButtonRelease, canvasPt(0.45, 0.72), Qt::LeftButton, Qt::NoButton);
    QCOMPARE(ctrl->undoCount(), undoBeforeInsertDrag + 1);
    const auto& masterPts1 = ctrl->darkroomState().params.toneCurve.master.points;
    QCOMPARE(static_cast<int>(masterPts1.size()), 3);
    QVERIFY(std::abs(masterPts1[1].x - 0.45) < 0.03);
    QVERIFY(std::abs(masterPts1[1].y - 0.72) < 0.03);

    // Drag the EXISTING interior point across multiple ticks -> must move smoothly & coalesce into 1 undo step
    sendCanvasMouse(QEvent::MouseButtonPress, canvasPt(masterPts1[1].x, masterPts1[1].y), Qt::LeftButton, Qt::LeftButton);
    sendCanvasMouse(QEvent::MouseMove, canvasPt(0.52, 0.62), Qt::NoButton, Qt::LeftButton);
    sendCanvasMouse(QEvent::MouseMove, canvasPt(0.56, 0.40), Qt::NoButton, Qt::LeftButton);
    sendCanvasMouse(QEvent::MouseButtonRelease, canvasPt(0.58, 0.36), Qt::LeftButton, Qt::NoButton);
    QCOMPARE(ctrl->undoCount(), undoBeforeInsertDrag + 2);
    const auto& masterPts2 = ctrl->darkroomState().params.toneCurve.master.points;
    QCOMPARE(static_cast<int>(masterPts2.size()), 3);
    QVERIFY(std::abs(masterPts2[1].x - 0.58) < 0.03);
    QVERIFY(std::abs(masterPts2[1].y - 0.36) < 0.03);

    // Mid-drag Undo must cancel active drag and NOT corrupt the white endpoint (1, 1)
    sendCanvasMouse(QEvent::MouseButtonPress, canvasPt(masterPts2[1].x, masterPts2[1].y), Qt::LeftButton, Qt::LeftButton);
    ctrl->undo();  // reverts to masterPts1
    ctrl->undo();  // removes inserted point -> back to Legacy (2 endpoints)
    sendCanvasMouse(QEvent::MouseMove, canvasPt(0.30, 0.20), Qt::NoButton, Qt::LeftButton);
    sendCanvasMouse(QEvent::MouseButtonRelease, canvasPt(0.30, 0.20), Qt::LeftButton, Qt::NoButton);
    QVERIFY(!ctrl->toneCurveMasterCustom());

    // Activate Color tab and verify mini color wheel sizes to non-zero layout dimensions (>= 70x70)
    auto* dock = win->findChild<QQuickItem*>(QStringLiteral("inspectorDock"));
    QVERIFY(dock != nullptr);
    dock->setProperty("activeGroup", QStringLiteral("color"));
    QTest::qWait(80);
    auto* miniWheel = findQuickItemByObjectName(dock, QStringLiteral("gradingMiniWheel_0"));
    QVERIFY(miniWheel != nullptr);
    QVERIFY2(miniWheel->width() >= 70.0 && miniWheel->height() >= 70.0,
             qPrintable(QStringLiteral("miniWheel size=%1x%2").arg(miniWheel->width()).arg(miniWheel->height())));
    QVERIFY(warnings.isEmpty());
}

void HistoryCurveColorTests::testDisplayV5RelativeWhiteBalanceUiController() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    const QString rasterPath = tmp.filePath(QStringLiteral("sample.png"));
    QVERIFY(makeColorfulGradientRaster(96, 72).save(rasterPath));

    rawlab::DevelopController ctrl;
    ctrl.setDataDir(dataDir);
    ctrl.openFile(rasterPath);
    QVERIFY(waitSettled(ctrl));
    QVERIFY(ctrl.isRasterPhoto());

    // New ordinary photo starts on v5; an explicit v4 stays in Kelvin (2000..15000).
    QCOMPARE(ctrl.processingVersion(), 5);
    ctrl.setProcessingVersion(4);
    const QVariantMap v4State = ctrl.wbDisplayState();
    QCOMPARE(v4State.value(QStringLiteral("relative")).toBool(), false);
    QCOMPARE(v4State.value(QStringLiteral("tempMin")).toDouble(), 2000.0);
    QCOMPARE(v4State.value(QStringLiteral("tempMax")).toDouble(), 15000.0);
    QCOMPARE(v4State.value(QStringLiteral("tempUnit")).toString(), QStringLiteral("K"));

    // Switch to v5 -> -100..100 relative WB slider, tint -100..100.
    ctrl.setProcessingVersion(5);
    const QVariantMap v5Init = ctrl.wbDisplayState();
    QCOMPARE(v5Init.value(QStringLiteral("relative")).toBool(), true);
    QCOMPARE(v5Init.value(QStringLiteral("tempMin")).toDouble(), -100.0);
    QCOMPARE(v5Init.value(QStringLiteral("tempMax")).toDouble(), 100.0);
    QCOMPARE(v5Init.value(QStringLiteral("tempStep")).toDouble(), 1.0);
    QCOMPARE(v5Init.value(QStringLiteral("tempDefault")).toDouble(), 0.0);
    QCOMPARE(v5Init.value(QStringLiteral("tempUnit")).toString(), QString());
    QCOMPARE(v5Init.value(QStringLiteral("tintMin")).toDouble(), -100.0);
    QCOMPARE(v5Init.value(QStringLiteral("tintMax")).toDouble(), 100.0);

    // Set +37 via UI setter -> stores exact Kelvin and reads back +37.
    ctrl.setWbTempDisplayValue(37.0, false);
    const double expectedK = rawlab::display_v5_wb::kelvinFromSlider(37.0);
    const double storedK = ctrl.wbTempKelvin();
    QVERIFY(std::abs(storedK - expectedK) < 0.05);
    const QVariantMap v5After = ctrl.wbDisplayState();
    QCOMPARE(std::lround(v5After.value(QStringLiteral("tempValue")).toDouble()), 37L);

    // Switch v5 -> v4: displays Kelvin, stored Kelvin unchanged.
    ctrl.setProcessingVersion(4);
    const QVariantMap v4After = ctrl.wbDisplayState();
    QCOMPARE(v4After.value(QStringLiteral("relative")).toBool(), false);
    QCOMPARE(v4After.value(QStringLiteral("tempUnit")).toString(), QStringLiteral("K"));
    QCOMPARE(ctrl.wbTempKelvin(), storedK);
    QCOMPARE(v4After.value(QStringLiteral("tempValue")).toDouble(), storedK);

    // Switch back to v5 and reset to 0 -> stores exact 6500 and clears modified flag.
    ctrl.setProcessingVersion(5);
    QCOMPARE(std::lround(ctrl.wbDisplayState().value(QStringLiteral("tempValue")).toDouble()), 37L);
    ctrl.setWbTempDisplayValue(0.0, false);
    QCOMPARE(ctrl.wbTempKelvin(), 6500.0);
    QVERIFY(!ctrl.colorGroupModified());

    // Real RAW at v5 keeps Kelvin 2000..15000 untouched.
    const QString rawPath = QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/bayer-demosaic.dng");
    QVERIFY(QFileInfo::exists(rawPath));
    ctrl.openFile(rawPath);
    QVERIFY(waitSettled(ctrl));
    QVERIFY(!ctrl.isRasterPhoto());
    ctrl.setProcessingVersion(5);
    const QVariantMap rawV5 = ctrl.wbDisplayState();
    QCOMPARE(rawV5.value(QStringLiteral("relative")).toBool(), false);
    QCOMPARE(rawV5.value(QStringLiteral("tempMin")).toDouble(), 2000.0);
    QCOMPARE(rawV5.value(QStringLiteral("tempMax")).toDouble(), 15000.0);
    QCOMPARE(rawV5.value(QStringLiteral("tempStep")).toDouble(), 10.0);
    QCOMPARE(rawV5.value(QStringLiteral("tempUnit")).toString(), QStringLiteral("K"));
    QCOMPARE(rawV5.value(QStringLiteral("tintMin")).toDouble(), -150.0);
    QCOMPARE(rawV5.value(QStringLiteral("tintMax")).toDouble(), 150.0);
}

QTEST_MAIN(HistoryCurveColorTests)
#include "history_curve_color_tests.moc"
