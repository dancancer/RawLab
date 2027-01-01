#include "../Bridge/CatalogModels.h"
#include "../Bridge/DevelopController.h"
#include "../Bridge/EditStoreBridge.h"
#include "../Bridge/GeometryOpticsTypes.h"
#include "../Bridge/Rfb1Encoder.h"
#include "../Viewport/CropOverlayItem.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

QString fixturePath(const QString& name) {
    return QDir(QString::fromUtf8(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(name));
}

bool readLe32(const std::vector<uint8_t>& buf, size_t off, uint32_t& out) {
    if (off + 4u > buf.size()) return false;
    out = static_cast<uint32_t>(buf[off]) |
          (static_cast<uint32_t>(buf[off + 1u]) << 8u) |
          (static_cast<uint32_t>(buf[off + 2u]) << 16u) |
          (static_cast<uint32_t>(buf[off + 3u]) << 24u);
    return true;
}

struct Rfb1RecordView {
    bool found = false;
    uint8_t valueType = 0u;
    uint8_t flags = 0u;
    std::vector<uint8_t> payload;
};

Rfb1RecordView rfb1FindRecord(const std::vector<uint8_t>& buf, uint16_t targetTag) {
    Rfb1RecordView out{};
    if (buf.size() < rawlab::kRfb1FrameHeaderBytes) return out;
    size_t pos = rawlab::kRfb1FrameHeaderBytes;
    while (pos + rawlab::kRfb1RecordHeaderBytes <= buf.size()) {
        const uint16_t tag = static_cast<uint16_t>(buf[pos] | (buf[pos + 1u] << 8u));
        const uint8_t vtype = buf[pos + 2u];
        const uint8_t flags = buf[pos + 3u];
        uint32_t len = 0u;
        if (!readLe32(buf, pos + 4u, len)) return out;
        pos += rawlab::kRfb1RecordHeaderBytes;
        if (pos + len > buf.size()) return out;
        if (tag == targetTag) {
            out.found = true;
            out.valueType = vtype;
            out.flags = flags;
            out.payload.assign(buf.begin() + static_cast<ptrdiff_t>(pos),
                               buf.begin() + static_cast<ptrdiff_t>(pos + len));
            return out;
        }
        pos += len;
    }
    return out;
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

bool containsChineseChar(const QString& text) {
    for (QChar ch : text) {
        const ushort code = ch.unicode();
        if (code >= 0x4E00 && code <= 0x9FFF) {
            return true;
        }
    }
    return false;
}

void validateCanonicalRecipe(const std::string& json) {
    sony2fuji_blob err{};
    const sony2fuji_status st = sony2fuji_edit_recipe_validate_json(json.c_str(), &err);
    const QString errMsg = (err.data != nullptr && err.size_bytes > 0u)
        ? QString::fromUtf8(static_cast<const char*>(err.data), static_cast<qsizetype>(err.size_bytes))
        : QString();
    sony2fuji_release_blob(&err);
    QVERIFY2(st == SONY2FUJI_STATUS_OK, qPrintable(QStringLiteral("Recipe invalid: %1\nJSON: %2").arg(errMsg, QString::fromStdString(json))));
}

}  // namespace

class GeometryOpticsTests : public QObject {
    Q_OBJECT

private slots:
    void testGeometryBoundsAndOutputSizing();
    void testRfb1GeometryOpticsEncoding();
    void testCanonicalRecipeValidationAndStoreInterop();
    void testWorkerGeometryFramingLensfunAndUndo();
    void testQmlCropOverlayDragMidDragUndoAndLocales();
};

void GeometryOpticsTests::testGeometryBoundsAndOutputSizing() {
    // Zero-epsilon IEEE-754 double & float bounds check
    const std::vector<rawlab::GeometryState> edgeCases = {
        {0.3333334, 0.3333334, 0.6666667, 0.6666667, 0, false, false, 0.0, 0.0, 0.0},
        {0.9999, 0.9999, 0.5, 0.5, 9, false, false, 99.0, 5.0, -5.0},
        {-0.5, -0.25, -0.1, 0.0, -2, false, false, -99.0, -2.0, 2.0},
        {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
         std::numeric_limits<double>::quiet_NaN(), -std::numeric_limits<double>::infinity(),
         1, true, false, std::numeric_limits<double>::quiet_NaN(),
         std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()},
    };
    for (const auto& raw : edgeCases) {
        const rawlab::GeometryState g = raw.normalized();
        QVERIFY(g.cropX >= 0.0 && g.cropX <= 1.0 - rawlab::GeometryState::kMinCropSpan);
        QVERIFY(g.cropY >= 0.0 && g.cropY <= 1.0 - rawlab::GeometryState::kMinCropSpan);
        QVERIFY(g.cropWidth >= rawlab::GeometryState::kMinCropSpan);
        QVERIFY(g.cropHeight >= rawlab::GeometryState::kMinCropSpan);
        QVERIFY(g.cropX + g.cropWidth <= 1.0);
        QVERIFY(g.cropY + g.cropHeight <= 1.0);
        QVERIFY(static_cast<double>(static_cast<float>(g.cropX)) +
                static_cast<double>(static_cast<float>(g.cropWidth)) <= 1.0 + 1e-6);
        QVERIFY(static_cast<double>(static_cast<float>(g.cropY)) +
                static_cast<double>(static_cast<float>(g.cropHeight)) <= 1.0 + 1e-6);
        QVERIFY(g.quarterTurns >= 0 && g.quarterTurns <= 3);
        QVERIFY(g.straightenDegrees >= -45.0 && g.straightenDegrees <= 45.0);
        QVERIFY(g.perspectiveHorizontal >= -1.0 && g.perspectiveHorizontal <= 1.0);
        QVERIFY(g.perspectiveVertical >= -1.0 && g.perspectiveVertical <= 1.0);
    }

    // C ABI sony2fuji_geometry_output_size: 90 deg rotation swaps W x H; 50% crop halves W x H
    rawlab::GeometryState rot{};
    rot.quarterTurns = 1;
    uint32_t outW = 0u;
    uint32_t outH = 0u;
    QVERIFY(rot.computeOutputSize(6000u, 4000u, outW, outH));
    QCOMPARE(outW, 4000u);
    QCOMPARE(outH, 6000u);

    rawlab::GeometryState halfCrop{};
    halfCrop.cropX = 0.25;
    halfCrop.cropY = 0.25;
    halfCrop.cropWidth = 0.5;
    halfCrop.cropHeight = 0.5;
    QVERIFY(halfCrop.computeOutputSize(6000u, 4000u, outW, outH));
    QCOMPARE(outW, 3000u);
    QCOMPARE(outH, 2000u);

    // Crop box remapping across quarter-turn rotations and flips
    rawlab::GeometryState box{};
    box.cropX = 0.1;
    box.cropY = 0.2;
    box.cropWidth = 0.4;
    box.cropHeight = 0.3;
    const rawlab::GeometryState cw = box.rotatedByQuarterTurns(1);
    QCOMPARE(cw.quarterTurns, 1);
    QVERIFY(std::abs(cw.cropX - 0.5) < 1e-5);  // 1 - (0.2 + 0.3)
    QVERIFY(std::abs(cw.cropY - 0.1) < 1e-5);
    QVERIFY(std::abs(cw.cropWidth - 0.3) < 1e-5);
    QVERIFY(std::abs(cw.cropHeight - 0.4) < 1e-5);
    const rawlab::GeometryState roundTrip = cw.rotatedByQuarterTurns(-1);
    QCOMPARE(roundTrip, box);

    const rawlab::GeometryState fh = box.toggledFlipHorizontal();
    QVERIFY(fh.flipHorizontal);
    QVERIFY(std::abs(fh.cropX - 0.5) < 1e-5);
    QCOMPARE(fh.toggledFlipHorizontal(), box);

    // GeometryState::operator== distinguishes 1e-6 quantization steps & setCropComponentPercent shrinks span when full-width
    rawlab::GeometryState a{};
    rawlab::GeometryState b{};
    b.cropX = 1e-6;
    b.cropWidth = 1.0 - 1e-6;
    QVERIFY(a != b);
    const rawlab::GeometryState shrunk = rawlab::setCropComponentPercent(a, 0, 15.0, 1000.0, 1000.0, std::nullopt);
    QVERIFY(std::abs(shrunk.cropX - 0.15) < 1e-5);
    QVERIFY(std::abs(shrunk.cropWidth - 0.85) < 1e-5);
}

void GeometryOpticsTests::testRfb1GeometryOpticsEncoding() {
    rawlab::SdrDevelopParams base{};
    base.geometry.cropX = 0.1;
    base.geometry.cropY = 0.15;
    base.geometry.cropWidth = 0.7;
    base.geometry.cropHeight = 0.65;
    base.geometry.quarterTurns = 1;
    base.geometry.flipHorizontal = true;
    base.geometry.straightenDegrees = -2.5;
    base.geometry.perspectiveHorizontal = 0.2;
    base.geometry.perspectiveVertical = -0.35;
    base.lensCorrection.distortion = true;
    base.lensCorrection.tca = true;
    base.lensCorrection.vignetting = true;
    base.lensCorrection.autoCrop = false;
    base.lensCorrection.manual = false;
    base.lensCorrection.defringePurpleAmount = 6.5f;
    base.lensCorrection.defringePurpleHue = 42.0f;
    base.lensCorrection.defringeGreenAmount = 3.0f;
    base.lensCorrection.defringeGreenHue = 58.0f;

    QVERIFY(!base.hasNeutralAdjustments());

    const auto snapAuto = rawlab::encodeFullSnapshot(base);
    const auto schemaRec = rfb1FindRecord(snapAuto, static_cast<uint16_t>(rawlab::Rfb1Tag::SchemaVersion));
    QVERIFY(schemaRec.found && schemaRec.payload.size() == 4u);
    uint32_t schemaVer = 0u;
    QVERIFY(readLe32(schemaRec.payload, 0u, schemaVer));
    QVERIFY(schemaVer >= 20u);
    const uint16_t allTags[] = {
        0x0600, 0x0601, 0x0602, 0x0603, 0x0604, 0x0605, 0x0606, 0x0607, 0x0608, 0x0609,
        0x0610, 0x0611, 0x0612, 0x0613, 0x0614, 0x0615, 0x0616, 0x0617, 0x0618
    };
    for (uint16_t tag : allTags) {
        QVERIFY2(rfb1FindRecord(snapAuto, tag).found, qPrintable(QStringLiteral("Missing RFB1 tag 0x%1").arg(tag, 4, 16, QLatin1Char('0'))));
    }
    // Automatic mode encodes LensProfileId as Null(Utf8)
    const auto autoPid = rfb1FindRecord(snapAuto, 0x0614);
    QCOMPARE(autoPid.flags, static_cast<uint8_t>(1u));
    QVERIFY(autoPid.payload.empty());

    // Manual mode without selected profile encodes sentinel
    rawlab::SdrDevelopParams manualEmpty = base;
    manualEmpty.lensCorrection.manual = true;
    manualEmpty.lensCorrection.profileId.clear();
    const auto patchSentinel = rawlab::encodeIncrementalPatch(base, manualEmpty);
    const auto sentRec = rfb1FindRecord(patchSentinel, 0x0614);
    QVERIFY(sentRec.found);
    QCOMPARE(sentRec.flags, static_cast<uint8_t>(0u));
    QCOMPARE(std::string(sentRec.payload.begin(), sentRec.payload.end()),
             std::string(rawlab::LensCorrectionState::kManualRequiredSentinel));
    QVERIFY(!rfb1FindRecord(patchSentinel, 0x0600).found);

    // Manual mode with multiline profile ID (including leading '\n' when Maker empty)
    rawlab::SdrDevelopParams manualSelected = manualEmpty;
    manualSelected.lensCorrection.profileId = "\nTest 24mm f/2.8\nRawLab Test\n1.000000";
    const auto patchSelected = rawlab::encodeIncrementalPatch(manualEmpty, manualSelected);
    const auto selRec = rfb1FindRecord(patchSelected, 0x0614);
    QVERIFY(selRec.found);
    QCOMPARE(std::string(selRec.payload.begin(), selRec.payload.end()), manualSelected.lensCorrection.profileId);

    // Returning to automatic transitions Utf8 -> Null(Utf8)
    const auto patchBackAuto = rawlab::encodeIncrementalPatch(manualSelected, base);
    const auto backRec = rfb1FindRecord(patchBackAuto, 0x0614);
    QVERIFY(backRec.found);
    QCOMPARE(backRec.flags, static_cast<uint8_t>(1u));

    // Raster suppresses profile fields/ID while preserving Defringe
    rawlab::SdrDevelopParams raster = manualSelected;
    raster.rasterInput = true;
    const auto snapRaster = rawlab::encodeFullSnapshot(raster);
    const auto rDist = rfb1FindRecord(snapRaster, 0x0610);
    const auto rPid = rfb1FindRecord(snapRaster, 0x0614);
    const auto rDefr = rfb1FindRecord(snapRaster, 0x0615);
    QVERIFY(rDist.found && rDist.payload.size() == 1u && rDist.payload[0] == 0u);
    QVERIFY(rPid.found && rPid.flags == 1u);
    QVERIFY(rDefr.found && rDefr.payload.size() == 4u);
}

void GeometryOpticsTests::testCanonicalRecipeValidationAndStoreInterop() {
    rawlab::CatalogRepository catalog;
    catalog.reload();

    // 1. RAW recipe with full geometry + lens correction + defringe
    rawlab::DarkroomState rawState{};
    rawState.params.geometry.cropX = 0.08;
    rawState.params.geometry.cropY = 0.12;
    rawState.params.geometry.cropWidth = 0.80;
    rawState.params.geometry.cropHeight = 0.72;
    rawState.params.geometry.quarterTurns = 1;
    rawState.params.geometry.flipHorizontal = true;
    rawState.params.geometry.straightenDegrees = -3.4;
    rawState.params.geometry.perspectiveHorizontal = 0.18;
    rawState.params.geometry.perspectiveVertical = -0.25;
    rawState.params.lensCorrection.distortion = true;
    rawState.params.lensCorrection.tca = true;
    rawState.params.lensCorrection.vignetting = true;
    rawState.params.lensCorrection.autoCrop = true;
    rawState.params.lensCorrection.manual = true;
    rawState.params.lensCorrection.profileId = "RawLab\nTest 24mm f/2.8\nRawLab Test\n1.000000";
    rawState.params.lensCorrection.defringePurpleAmount = 7.5f;
    rawState.params.lensCorrection.defringePurpleHue = 45.0f;
    rawState.params.lensCorrection.defringeGreenAmount = 4.0f;
    rawState.params.lensCorrection.defringeGreenHue = 62.0f;

    rawlab::ExportOptions expOpts{};
    expOpts.outputPath = QStringLiteral("/tmp/p2c_validated_out.jpg");

    const std::string rawJson = rawlab::buildCanonicalEditStateJson(rawState, catalog, false, fixturePath(QStringLiteral("linear-lens.dng")), &expOpts);
    validateCanonicalRecipe(rawJson);
    const QJsonObject rawDoc = QJsonDocument::fromJson(QByteArray::fromStdString(rawJson)).object();
    QVERIFY(rawDoc.value(QStringLiteral("schema_version")).toInt() >= 20);
    QVERIFY(rawDoc.value(QStringLiteral("edits")).toObject().contains(QStringLiteral("geometry")));
    QVERIFY(rawDoc.value(QStringLiteral("edits")).toObject().contains(QStringLiteral("lens_correction")));

    // 2. Raster recipe suppresses profile fields while preserving geometry & defringe
    rawlab::DarkroomState rasterState = rawState;
    rasterState.params.rasterInput = true;
    const std::string rasterJson = rawlab::buildCanonicalEditStateJson(rasterState, catalog, true, fixturePath(QStringLiteral("golden-raster.png")), &expOpts);
    validateCanonicalRecipe(rasterJson);
    const QJsonObject rasterLens = QJsonDocument::fromJson(QByteArray::fromStdString(rasterJson))
        .object().value(QStringLiteral("edits")).toObject().value(QStringLiteral("lens_correction")).toObject();
    QCOMPARE(rasterLens.value(QStringLiteral("distortion")).toBool(true), false);
    QVERIFY(!rasterLens.contains(QStringLiteral("profile_id")));
    QVERIFY(rasterLens.value(QStringLiteral("defringe_purple_amount")).toDouble() > 7.0);

    // 3. With Master Recipe active at strength 0.7 (SessionState mode via sony2fuji_apply_params_json)
    QVERIFY2(!catalog.masterRecipes().empty(), "Bundled Master Recipes must load for validation");
    {
        rawlab::DarkroomState recipeState = rawState;
        recipeState.lookKind = QStringLiteral("recipe");
        recipeState.lookId = catalog.masterRecipes().front().id;
        recipeState.params.lookStrength = 0.7f;
        const std::string recJson = rawlab::buildCanonicalEditStateJson(recipeState, catalog, false, fixturePath(QStringLiteral("bayer-demosaic.dng")));
        sony2fuji_session* sess = nullptr;
        QCOMPARE(sony2fuji_session_create(&sess), SONY2FUJI_STATUS_OK);
        const sony2fuji_status sessSt = sony2fuji_apply_params_json(sess, recJson.c_str());
        sony2fuji_session_destroy(sess);
        QVERIFY2(sessSt == SONY2FUJI_STATUS_OK, qPrintable(QString::fromUtf8(sony2fuji_status_message(sessSt))));
    }

    // 4. EditStoreBridge SQLite round-trip + native macOS store open + orthogonal key preservation
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString photoPath = tempDir.filePath(QStringLiteral("sample.dng"));
    QVERIFY(QFile::copy(fixturePath(QStringLiteral("linear-lens.dng")), photoPath));

    rawlab::EditStoreBridge store;
    store.setDataDir(tempDir.path());
    QString err;
    QVERIFY2(store.savePhotoEdit(photoPath, rawState, false, &err), qPrintable(err));

    rawlab::DarkroomState loaded{};
    QVERIFY2(store.loadPhotoEdit(photoPath, catalog, loaded, &err, true), qPrintable(err));
    QCOMPARE(loaded.params.geometry, rawState.params.geometry.normalized());
    QCOMPARE(loaded.params.lensCorrection, rawState.params.lensCorrection.normalized(false));

    // Verify native macOS store strict validation reads the exact saved record
    sony2fuji_store* nativeStore = nullptr;
    QCOMPARE(sony2fuji_store_open(tempDir.path().toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &nativeStore), SONY2FUJI_STATUS_OK);
    QVERIFY(nativeStore != nullptr);

    sony2fuji_blob recJsonBlob{};
    int32_t found = 0;
    QCOMPARE(sony2fuji_edits_get(nativeStore, photoPath.toUtf8().constData(), 0, &found, &recJsonBlob), SONY2FUJI_STATUS_OK);
    QCOMPARE(found, 1);
    const QJsonObject macRec = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(recJsonBlob.data), static_cast<qsizetype>(recJsonBlob.size_bytes))
    ).object();
    sony2fuji_release_blob(&recJsonBlob);
    const QJsonObject macState = macRec.value(QStringLiteral("state")).toObject();
    const QJsonObject macSettings = macState.value(QStringLiteral("settings")).toObject();
    QVERIFY(macSettings.contains(QStringLiteral("geometry")));
    QVERIFY(macSettings.contains(QStringLiteral("lensCorrection")));

    // Orthogonal unknown field preservation + neutral reset behavior
    QJsonObject mutatedRec = macRec;
    QJsonObject mutatedState = macState;
    QJsonObject mutatedSettings = macSettings;
    mutatedSettings.insert(QStringLiteral("cameraCalibration"), QJsonObject{{QStringLiteral("enabled"), true}});
    mutatedState.insert(QStringLiteral("settings"), mutatedSettings);
    mutatedRec.insert(QStringLiteral("state"), mutatedState);
    const QByteArray mutatedBytes = QJsonDocument(mutatedRec).toJson(QJsonDocument::Compact);
    QCOMPARE(sony2fuji_edits_upsert(nativeStore, photoPath.toUtf8().constData(), mutatedBytes.constData()), SONY2FUJI_STATUS_OK);
    sony2fuji_store_close(nativeStore);

    // Reload so preservedSettings picks up cameraCalibration, then reset geometry/lens -> cameraCalibration survives
    rawlab::DarkroomState reloadedForReset{};
    QVERIFY(store.loadPhotoEdit(photoPath, catalog, reloadedForReset, &err, true));
    QVERIFY(reloadedForReset.preservedSettings.value(QStringLiteral("cameraCalibration")).toObject().value(QStringLiteral("enabled")).toBool());
    reloadedForReset.params.geometry = rawlab::GeometryState{};
    reloadedForReset.params.lensCorrection = rawlab::LensCorrectionState{};
    QVERIFY2(store.savePhotoEdit(photoPath, reloadedForReset, false, &err), qPrintable(err));
    QVERIFY(store.loadPhotoEdit(photoPath, catalog, loaded, &err, true));
    QVERIFY(loaded.params.geometry.isDefault());
    QVERIFY(loaded.params.lensCorrection.isDefault());
    QVERIFY(loaded.preservedSettings.value(QStringLiteral("cameraCalibration")).toObject().value(QStringLiteral("enabled")).toBool());

    // Pure photo with no orthogonal keys deletes record when neutral
    rawlab::DarkroomState neutralState{};
    neutralState.params.waveletDenoise = rawlab::WaveletDenoiseState::baseline(neutralState.params.processingVersion, false, false, false);
    const QString photo2 = tempDir.filePath(QStringLiteral("sample2.dng"));
    QVERIFY(QFile::copy(fixturePath(QStringLiteral("linear-lens.dng")), photo2));
    QVERIFY2(store.savePhotoEdit(photo2, rawState, false, &err), qPrintable(err));
    QVERIFY2(store.savePhotoEdit(photo2, neutralState, false, &err), qPrintable(err));
    rawlab::DarkroomState loaded2{};
    QVERIFY(!store.loadPhotoEdit(photo2, catalog, loaded2, &err, true));

    // Master Recipe record without geometry/lensCorrection does NOT backfill them on load
    QVERIFY(!catalog.masterRecipes().empty());
    {
        rawlab::DarkroomState recOnly{};
        recOnly.lookKind = QStringLiteral("recipe");
        recOnly.lookId = catalog.masterRecipes().front().id;
        QVERIFY2(store.savePhotoEdit(photo2, recOnly, false, &err), qPrintable(err));
        rawlab::DarkroomState recLoaded{};
        QVERIFY(store.loadPhotoEdit(photo2, catalog, recLoaded, &err, true));
        QVERIFY(recLoaded.params.geometry.isDefault());
        QVERIFY(recLoaded.params.lensCorrection.isDefault());
    }

    // Cross-platform Raster lensCorrection (macOS DisplayLensCorrection) survives unrelated Linux save
    const QString rasterPhoto = tempDir.filePath(QStringLiteral("mac_raster.png"));
    QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), rasterPhoto));
    rawlab::DarkroomState macRasterState{};
    macRasterState.preservedSettings.insert(
        QStringLiteral("lensCorrection"),
        QJsonObject{{QStringLiteral("distortion"), true}, {QStringLiteral("focalLength"), 35.0}, {QStringLiteral("cropFactor"), 1.0}}
    );
    macRasterState.params.exposureEv = 0.5f;
    QVERIFY2(store.savePhotoEdit(rasterPhoto, macRasterState, true, &err), qPrintable(err));
    rawlab::DarkroomState macRasterReloaded{};
    QVERIFY(store.loadPhotoEdit(rasterPhoto, catalog, macRasterReloaded, &err, true));
    const QJsonObject preservedLens = macRasterReloaded.preservedSettings.value(QStringLiteral("lensCorrection")).toObject();
    QCOMPARE(preservedLens.value(QStringLiteral("distortion")).toBool(false), true);
    QCOMPARE(preservedLens.value(QStringLiteral("focalLength")).toDouble(0.0), 35.0);
}

void GeometryOpticsTests::testWorkerGeometryFramingLensfunAndUndo() {
    qputenv("RAWLAB_LENSFUN_DB_DIR", fixturePath(QStringLiteral("lenses.xml")).toUtf8());
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    rawlab::DevelopController ctrl;
    ctrl.setAutoSaveTimerEnabled(false);
    ctrl.setDataDir(tempDir.path());

    // 1. Open bayer-demosaic.dng: verify rotation swaps native dimensions & frame aspect
    ctrl.openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
    QVERIFY(waitSettled(ctrl));
    const int origNativeW = ctrl.nativeWidth();
    const int origNativeH = ctrl.nativeHeight();
    QVERIFY(origNativeW > 0 && origNativeH > 0);
    const QImage baseImg = ctrl.latestFrame()->image;

    ctrl.rotateRight90();
    QVERIFY(waitSettled(ctrl));
    QCOMPARE(ctrl.nativeWidth(), origNativeH);
    QCOMPARE(ctrl.nativeHeight(), origNativeW);
    QCOMPARE(ctrl.latestFrame()->image.width(), baseImg.height());
    QCOMPARE(ctrl.latestFrame()->image.height(), baseImg.width());

    // Undo rotation back to original
    QVERIFY(ctrl.canUndo());
    ctrl.undo();
    QVERIFY(waitSettled(ctrl));
    QCOMPARE(ctrl.nativeWidth(), origNativeW);
    QCOMPARE(ctrl.nativeHeight(), origNativeH);

    // 2. Crop framing preview vs cropped output lifecycle (including Compare-Before exit recovery!)
    ctrl.setCropToolActive(true);
    QVERIFY(ctrl.cropToolActive());
    ctrl.setCropRect(0.25, 0.25, 0.5, 0.5, false);
    QCoreApplication::processEvents();
    // Framing preview stays full uncropped canvas while croppedDimensionsText reflects halved size
    QCOMPARE(ctrl.latestFrame()->image.size(), baseImg.size());
    QVERIFY(ctrl.croppedDimensionsText().contains(QString::number(origNativeW / 2)));

    // Pressing Compare (\) while in crop mode exits crop mode; releasing Compare MUST render cropped output!
    ctrl.setComparingBefore(true);
    QVERIFY(!ctrl.cropToolActive());
    ctrl.setComparingBefore(false);
    QVERIFY(waitSettled(ctrl));
    QVERIFY(!ctrl.latestFrame()->isUncroppedFramingPreview);
    QCOMPARE(ctrl.nativeWidth(), origNativeW / 2);
    QCOMPARE(ctrl.nativeHeight(), origNativeH / 2);
    QVERIFY(ctrl.latestFrame()->image.width() < baseImg.width());

    // Re-enter crop mode on already-cropped photo -> uncropped framing preview -> exit renders cropped output
    ctrl.setCropToolActive(true);
    QVERIFY(waitSettled(ctrl));
    QVERIFY(ctrl.latestFrame()->isUncroppedFramingPreview);
    QCOMPARE(ctrl.latestFrame()->image.size(), baseImg.size());
    ctrl.setCropToolActive(false);
    QVERIFY(!ctrl.cropToolActive());
    QVERIFY(waitSettled(ctrl));
    QVERIFY(!ctrl.latestFrame()->isUncroppedFramingPreview);
    QCOMPARE(ctrl.nativeWidth(), origNativeW / 2);
    QCOMPARE(ctrl.nativeHeight(), origNativeH / 2);

    // Reset crop, test multi-tick straighten coalescing + perspective pixel delta
    ctrl.resetCropAndTransform();
    QVERIFY(waitSettled(ctrl));
    const int undoBefore = ctrl.undoCount();
    ctrl.setStraightenDegrees(2.0, true);
    ctrl.setStraightenDegrees(4.5, true);
    ctrl.setStraightenDegrees(6.0, false);
    QVERIFY(waitSettled(ctrl));
    QCOMPARE(ctrl.undoCount(), undoBefore + 1);
    QVERIFY(ctrl.undoActionText().contains(ctrl.trKey(QStringLiteral("拉直"))));

    const QImage straightImg = ctrl.latestFrame()->image;
    const int straightNativeW = ctrl.nativeWidth();
    const int straightNativeH = ctrl.nativeHeight();
    ctrl.setPerspectiveVertical(-40.0, false);
    QVERIFY(waitSettled(ctrl));
    // Perspective shrinks inscribed output canvas and warps pixels
    QVERIFY(ctrl.nativeWidth() < straightNativeW && ctrl.nativeHeight() < straightNativeH);
    const QImage perspScaled = ctrl.latestFrame()->image.scaled(straightImg.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QVERIFY(imageMeanAbsDiff(straightImg, perspScaled) > 0.5);
    ctrl.undo();
    QVERIFY(waitSettled(ctrl));
    QCOMPARE(ctrl.nativeWidth(), straightNativeW);
    QCOMPARE(ctrl.nativeHeight(), straightNativeH);
    QCOMPARE(imageMeanAbsDiff(straightImg, ctrl.latestFrame()->image), 0.0);

    // 3. Lensfun inspection + Distortion & Vignetting on linear-lens.dng + lenses.xml
    ctrl.openFile(fixturePath(QStringLiteral("linear-lens.dng")));
    QVERIFY(waitSettled(ctrl));
    QVERIFY(ctrl.supportsLensProfileCorrection());
    const QVariantMap rep0 = ctrl.lensReport();
    QVERIFY(rep0.value(QStringLiteral("supported")).toBool());
    QVERIFY(rep0.value(QStringLiteral("valid")).toBool());
    QVERIFY(rep0.value(QStringLiteral("candidateCount")).toInt() >= 4);
    QVERIFY(rep0.value(QStringLiteral("selectedProfileTitle")).toString().contains(QStringLiteral("Test 24mm")));
    const QImage lensBase = ctrl.latestFrame()->image;

    ctrl.setLensVignetting(true);
    QVERIFY(waitSettled(ctrl));
    const QImage vigImg = ctrl.latestFrame()->image;
    QVERIFY2(imageMeanAbsDiff(lensBase, vigImg) > 0.5, "Lensfun vignetting should modify rendered pixels");

    ctrl.setLensDistortion(true);
    QVERIFY(waitSettled(ctrl));
    const QImage distImg = ctrl.latestFrame()->image;
    QVERIFY2(imageMeanAbsDiff(vigImg, distImg) > 0.5, "Lensfun distortion should modify rendered pixels");
    const QVariantMap repApplied = ctrl.lensReport();
    QVERIFY(repApplied.value(QStringLiteral("statusMessage")).toString().contains(ctrl.trKey(QStringLiteral("已校正"))));

    // Search + manual multiline profile ID selection (Test 50mm f/2 has positive k1=+0.04 pincushion -> autoCrop > 1.0)
    const QVariantList filtered = ctrl.filteredLensCandidates(QStringLiteral("50mm"));
    QCOMPARE(filtered.size(), 1);
    const QString id50 = filtered.first().toMap().value(QStringLiteral("id")).toString();
    QVERIFY(id50.contains(QLatin1Char('\n')));
    ctrl.selectLensProfile(id50);
    QVERIFY(waitSettled(ctrl));
    QCOMPARE(ctrl.lensCorrectionState().value(QStringLiteral("profileId")).toString(), id50);
    QVERIFY2(!ctrl.lensReport().value(QStringLiteral("cropScaleText")).toString().isEmpty(),
             qPrintable(QStringLiteral("Expected auto-crop readout on pincushion profile, status=%1")
                        .arg(ctrl.lensReport().value(QStringLiteral("statusMessage")).toString())));

    // 4. Large Lensfun DB (> 512 lenses) must NOT fail inspection or drop candidates
    {
        QFile bigXml(tempDir.filePath(QStringLiteral("big_lenses.xml")));
        QVERIFY(bigXml.open(QIODevice::WriteOnly | QIODevice::Truncate));
        bigXml.write("<lensdatabase version=\"1\">\n<mount><name>RawLab Test</name></mount>\n"
                     "<camera><maker>RawLab</maker><model>Test Camera</model><mount>RawLab Test</mount><cropfactor>1</cropfactor></camera>\n");
        for (int i = 0; i < 600; ++i) {
            bigXml.write(QStringLiteral("<lens><maker>RawLab</maker><model>Catalog Lens %1mm</model><mount>RawLab Test</mount><cropfactor>1</cropfactor>"
                                        "<calibration><distortion model=\"poly3\" focal=\"24\" k1=\"-0.02\"/></calibration></lens>\n").arg(i).toUtf8());
        }
        bigXml.write("</lensdatabase>\n");
        bigXml.close();
        qputenv("RAWLAB_LENSFUN_DB_DIR", bigXml.fileName().toUtf8());
        rawlab::DevelopController bigCtrl;
        bigCtrl.setAutoSaveTimerEnabled(false);
        bigCtrl.setDataDir(tempDir.path());
        bigCtrl.openFile(fixturePath(QStringLiteral("linear-lens.dng")));
        QVERIFY(waitSettled(bigCtrl));
        QCOMPARE(bigCtrl.lensReport().value(QStringLiteral("candidateCount")).toInt(), 600);
        qputenv("RAWLAB_LENSFUN_DB_DIR", fixturePath(QStringLiteral("lenses.xml")).toUtf8());
    }

    // 5. Raster photo disables lens profile switches while permitting Defringe & Straighten
    ctrl.openFile(fixturePath(QStringLiteral("golden-raster.png")));
    QVERIFY(waitSettled(ctrl));
    QVERIFY(!ctrl.supportsLensProfileCorrection());
    ctrl.setLensDistortion(true);
    QCOMPARE(ctrl.lensCorrectionState().value(QStringLiteral("distortion")).toBool(), false);
    ctrl.setDefringePurpleAmount(12.0, false);
    ctrl.setStraightenDegrees(5.0, false);
    QVERIFY(waitSettled(ctrl));
    QVERIFY(ctrl.defringeModified());
    QVERIFY(ctrl.cropModified());
}

void GeometryOpticsTests::testQmlCropOverlayDragMidDragUndoAndLocales() {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QQmlApplicationEngine engine;
    QList<QQmlError> qmlWarnings;
    QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine, [&](const QList<QQmlError>& errs) {
        qmlWarnings.append(errs);
    });
    engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
    QVERIFY2(!engine.rootObjects().isEmpty(), "Failed to instantiate Main.qml");
    QVERIFY2(qmlWarnings.isEmpty(), "Unexpected QML runtime warnings on Main.qml");

    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    QVERIFY(window != nullptr);
    window->resize(1440, 920);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window));

    auto* ctrl = window->property("controller").value<rawlab::DevelopController*>();
    QVERIFY(ctrl != nullptr);
    ctrl->setAutoSaveTimerEnabled(false);

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    ctrl->setDataDir(tempDir.path());

    ctrl->openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
    QVERIFY(waitSettled(*ctrl));

    // Activate crop mode via QML toggleCropMode()
    QVERIFY(QMetaObject::invokeMethod(window, "toggleCropMode"));
    QVERIFY(ctrl->cropToolActive());
    QObject* dock = window->property("inspectorDock").value<QObject*>();
    QVERIFY(dock != nullptr);
    QCOMPARE(dock->property("activeGroup").toString(), QStringLiteral("geometry"));

    // Lock 16:9 aspect preset (id = 5)
    ctrl->setCropAspectPreset(5);
    QVERIFY(ctrl->cropAspectLocked());

    auto* overlay = qobject_cast<rawlab::CropOverlayItem*>(
        findQuickItemByObjectName(window->contentItem(), QStringLiteral("cropOverlayItem"))
    );
    QVERIFY(overlay != nullptr);
    QVERIFY(QTest::qWaitFor([&] {
        return overlay->isVisible() && overlay->imageBounds().width() > 20.0 && overlay->imageBounds().height() > 20.0;
    }, 5000));

    auto sendOverlayMouse = [&](QEvent::Type type, const QPointF& localPos, Qt::MouseButton btn, Qt::MouseButtons btns) {
        QMouseEvent ev(type, localPos, localPos, btn, btns, Qt::NoModifier);
        QCoreApplication::sendEvent(overlay, &ev);
    };

    const QRectF bounds = overlay->imageBounds();
    const QVariantMap g0 = ctrl->geometryState();
    const QPointF brLocal(
        bounds.x() + (g0.value(QStringLiteral("cropX")).toDouble() + g0.value(QStringLiteral("cropWidth")).toDouble()) * bounds.width(),
        bounds.y() + (g0.value(QStringLiteral("cropY")).toDouble() + g0.value(QStringLiteral("cropHeight")).toDouble()) * bounds.height()
    );
    const QPointF pMid = brLocal - QPointF(bounds.width() * 0.12, bounds.height() * 0.08);
    const QPointF pEnd = brLocal - QPointF(bounds.width() * 0.22, bounds.height() * 0.15);

    const int undoBeforeDrag = ctrl->undoCount();
    sendOverlayMouse(QEvent::MouseButtonPress, brLocal, Qt::LeftButton, Qt::LeftButton);
    sendOverlayMouse(QEvent::MouseMove, pMid, Qt::NoButton, Qt::LeftButton);
    sendOverlayMouse(QEvent::MouseMove, pEnd, Qt::NoButton, Qt::LeftButton);
    sendOverlayMouse(QEvent::MouseButtonRelease, pEnd, Qt::LeftButton, Qt::NoButton);
    QCoreApplication::processEvents();

    const QVariantMap g1 = ctrl->geometryState();
    QVERIFY(g1.value(QStringLiteral("cropWidth")).toDouble() < g0.value(QStringLiteral("cropWidth")).toDouble() - 0.05);
    QCOMPARE(ctrl->undoCount(), undoBeforeDrag + 1);

    // Verify 16:9 pixel-space aspect ratio preserved by corner drag
    uint32_t cw = 0u;
    uint32_t ch = 0u;
    QVERIFY(ctrl->uncroppedCanvasSize(cw, ch));
    const double actualAspect = (g1.value(QStringLiteral("cropWidth")).toDouble() * static_cast<double>(cw)) /
                                std::max(1.0, g1.value(QStringLiteral("cropHeight")).toDouble() * static_cast<double>(ch));
    QVERIFY2(std::abs(actualAspect - (16.0 / 9.0)) < 0.05, qPrintable(QStringLiteral("Aspect drift: %1").arg(actualAspect)));

    // Mid-drag external Undo must cleanly cancel active drag without corrupting state on release
    const QPointF br1Local(
        bounds.x() + (g1.value(QStringLiteral("cropX")).toDouble() + g1.value(QStringLiteral("cropWidth")).toDouble()) * bounds.width(),
        bounds.y() + (g1.value(QStringLiteral("cropY")).toDouble() + g1.value(QStringLiteral("cropHeight")).toDouble()) * bounds.height()
    );
    const QPointF p2Mid = br1Local - QPointF(bounds.width() * 0.10, bounds.height() * 0.10);
    const QPointF p2End = br1Local - QPointF(bounds.width() * 0.25, bounds.height() * 0.20);

    sendOverlayMouse(QEvent::MouseButtonPress, br1Local, Qt::LeftButton, Qt::LeftButton);
    sendOverlayMouse(QEvent::MouseMove, p2Mid, Qt::NoButton, Qt::LeftButton);
    QCoreApplication::processEvents();
    ctrl->undo();
    QCoreApplication::processEvents();
    const QVariantMap afterUndo = ctrl->geometryState();
    sendOverlayMouse(QEvent::MouseMove, p2End, Qt::NoButton, Qt::LeftButton);
    sendOverlayMouse(QEvent::MouseButtonRelease, p2End, Qt::LeftButton, Qt::NoButton);
    QCoreApplication::processEvents();
    QCOMPARE(ctrl->geometryState().value(QStringLiteral("cropWidth")).toDouble(),
             afterUndo.value(QStringLiteral("cropWidth")).toDouble());

    // Real window mouse grab + ungrab mid-drag cleanly cancels & finalizes gesture via mouseUngrabEvent()
    QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, overlay->mapToScene(br1Local).toPoint());
    sendOverlayMouse(QEvent::MouseMove, p2Mid, Qt::NoButton, Qt::LeftButton);
    overlay->ungrabMouse();
    QCoreApplication::processEvents();
    const QVariantMap afterUngrab = ctrl->geometryState();
    sendOverlayMouse(QEvent::MouseMove, p2End, Qt::NoButton, Qt::LeftButton);
    QCOMPARE(ctrl->geometryState().value(QStringLiteral("cropWidth")).toDouble(),
             afterUngrab.value(QStringLiteral("cropWidth")).toDouble());
    QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, overlay->mapToScene(p2End).toPoint());

    // 6-locale audit: every new P2-C trKey has non-empty translation & 0 Chinese leak in non-Chinese locales
    const QStringList p2cKeys = {
        QStringLiteral("几何"), QStringLiteral("裁切"), QStringLiteral("裁切与拉直"), QStringLiteral("编辑裁切框"),
        QStringLiteral("完成裁切"), QStringLiteral("自由"), QStringLiteral("原始比例"),
        QStringLiteral("三分网格"), QStringLiteral("黄金比例"), QStringLiteral("无网格"),
        QStringLiteral("画面比例"), QStringLiteral("锁定画面比例"), QStringLiteral("解锁画面比例"),
        QStringLiteral("交换横纵比例"), QStringLiteral("向左旋转 90°"), QStringLiteral("向右旋转 90°"),
        QStringLiteral("水平翻转"), QStringLiteral("垂直翻转"), QStringLiteral("拉直"),
        QStringLiteral("位置与尺寸"), QStringLiteral("裁切左边"), QStringLiteral("裁切上边"),
        QStringLiteral("裁切宽度"), QStringLiteral("裁切高度"), QStringLiteral("透视"),
        QStringLiteral("水平透视"), QStringLiteral("垂直透视"), QStringLiteral("重置几何编辑"),
        QStringLiteral("重置透视"), QStringLiteral("重置镜头校正"), QStringLiteral("重置去边"),
        QStringLiteral("镜头校正"), QStringLiteral("自动"), QStringLiteral("手动"),
        QStringLiteral("选择镜头"), QStringLiteral("搜索镜头"), QStringLiteral("未找到镜头"),
        QStringLiteral("畸变矫正"), QStringLiteral("畸变"), QStringLiteral("横向色差"),
        QStringLiteral("暗角校正"), QStringLiteral("自动裁边"), QStringLiteral("裁边"),
        QStringLiteral("去边"), QStringLiteral("紫边数量"), QStringLiteral("紫边色相"),
        QStringLiteral("绿边数量"), QStringLiteral("绿边色相"), QStringLiteral("裁切与几何"),
        QStringLiteral("关闭镜头选择"), QStringLiteral("已匹配镜头"), QStringLiteral("已校正"),
        QStringLiteral("未匹配镜头"), QStringLiteral("镜头校正已关闭"), QStringLiteral("镜头信息尚未就绪"),
        QStringLiteral("镜头数据库不可用"), QStringLiteral("未找到机身或传感器尺寸信息"),
        QStringLiteral("有多个匹配镜头，请手动选择"), QStringLiteral("此镜头没有所选校正的标定数据"),
        QStringLiteral("照片缺少有效焦距，未应用校正"), QStringLiteral("DNG 已执行内嵌 Stage3 处理，未叠加校正"),
        QStringLiteral("此输入不支持镜头校正"), QStringLiteral("未匹配镜头，请手动选择"),
        QStringLiteral("仅 RAW 照片支持镜头校正。")
    };
    const QList<QLocale> locales = {
        QLocale(QStringLiteral("zh_CN")), QLocale(QStringLiteral("en_US")),
        QLocale(QStringLiteral("de_DE")), QLocale(QStringLiteral("fr_FR")),
        QLocale(QStringLiteral("ja_JP")), QLocale(QStringLiteral("es_ES"))
    };
    const QLocale prevLocale;
    for (const QLocale& loc : locales) {
        QLocale::setDefault(loc);
        const bool isZhOrJa = (loc.language() == QLocale::Chinese || loc.language() == QLocale::Japanese);
        for (const QString& key : p2cKeys) {
            const QString translated = ctrl->trKey(key);
            QVERIFY2(!translated.isEmpty(), qPrintable(QStringLiteral("Empty trKey for %1 in %2").arg(key, loc.name())));
            if (!isZhOrJa) {
                QVERIFY2(!containsChineseChar(translated),
                         qPrintable(QStringLiteral("Chinese leak for '%1' -> '%2' in %3").arg(key, translated, loc.name())));
            }
        }
    }
    QLocale::setDefault(prevLocale);
    QVERIFY2(qmlWarnings.isEmpty(), "Unexpected QML runtime warnings during Geometry interaction");
    window->close();
}

QTEST_MAIN(GeometryOpticsTests)
#include "geometry_optics_tests.moc"
