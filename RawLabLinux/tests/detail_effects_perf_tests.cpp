#include "../Bridge/CatalogModels.h"
#include "../Bridge/DetailEffectsTypes.h"
#include "../Bridge/DevelopController.h"
#include "../Bridge/EditStoreBridge.h"
#include "../Bridge/Rfb1Encoder.h"
#include "../Bridge/Workflow/AdjustmentTransferBridge.h"
#include "../Viewport/RawViewportItem.h"
#include "../Workspace/WorkspaceFolderModel.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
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
#include <cstring>
#include <string>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

QString fixturePath(const QString& name) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(name));
}

QString cliBinaryPath() {
    return QDir(QStringLiteral(RAWLAB_LUTOOLS_BUILD_DIR))
        .filePath(QStringLiteral("bin/sony2fuji"));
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

QImage makeCheckerRaster(int w, int h) {
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        uchar* row = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const bool hi = ((x / 8) + (y / 8)) % 2 == 0;
            const int r = hi ? 210 : 48;
            const int g = (x * 255) / std::max(1, w - 1);
            const int b = (y * 255) / std::max(1, h - 1);
            row[x * 3 + 0] = static_cast<uchar>(r);
            row[x * 3 + 1] = static_cast<uchar>(g);
            row[x * 3 + 2] = static_cast<uchar>(b);
        }
    }
    return img;
}

}  // namespace

class DetailEffectsPerfTests : public QObject {
    Q_OBJECT

private slots:
    void testCaptureSharpeningWireRecipeAndPersistence() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(QFileInfo::exists(dngPath));

        // 1. RFB1 schema_version=27 vs v4_legacy + v2->legacy FullSnapshot fallback.
        rawlab::SdrDevelopParams v2Params{};
        v2Params.processingVersion = 4u;
        v2Params.captureSharpening = rawlab::CaptureSharpeningSettings::autoDefault();
        v2Params.captureSharpening.radiusMode = rawlab::CaptureSharpeningRadiusMode::Manual;
        v2Params.captureSharpening.radius = 0.88;
        v2Params.captureSharpening.thresholdMode = rawlab::CaptureSharpeningThresholdMode::Manual;
        v2Params.captureSharpening.threshold = 22.0;
        v2Params.captureSharpening.iterations = 7;
        v2Params.captureSharpening.antiRinging = false;
        v2Params.captureSharpening.cornerBoost = 0.24;
        v2Params.rawDetail = true;

        const auto snapV2 = rawlab::encodeFullSnapshot(v2Params);
        uint32_t schemaV2 = 0u;
        QVERIFY(rfb1FindTag(snapV2, static_cast<uint16_t>(rawlab::Rfb1Tag::SchemaVersion), &schemaV2));
        QCOMPARE(schemaV2, 27u);
        QVERIFY(rfb1FindTag(snapV2, 0x0015u));
        QVERIFY(rfb1FindTag(snapV2, 0x0016u));
        QVERIFY(rfb1FindTag(snapV2, 0x0017u));
        QVERIFY(rfb1FindTag(snapV2, 0x0018u));
        QVERIFY(rfb1FindTag(snapV2, 0x0019u));

        rawlab::SdrDevelopParams legacyParams = v2Params;
        legacyParams.captureSharpening = rawlab::CaptureSharpeningSettings::v4LegacyDefault();
        const auto snapLegacy = rawlab::encodeFullSnapshot(legacyParams);
        uint32_t schemaLegacy = 0u;
        QVERIFY(rfb1FindTag(snapLegacy, static_cast<uint16_t>(rawlab::Rfb1Tag::SchemaVersion), &schemaLegacy));
        QVERIFY(schemaLegacy < 27u);
        QVERIFY(!rfb1FindTag(snapLegacy, 0x0015u));
        QVERIFY(!rfb1FindTag(snapLegacy, 0x000Bu));

        rawlab::SdrDevelopParams legacyOffParams = legacyParams;
        legacyOffParams.captureSharpening = rawlab::CaptureSharpeningSettings::v4LegacyOff();
        legacyOffParams.rawDetail = false;
        const auto snapLegacyOff = rawlab::encodeFullSnapshot(legacyOffParams);
        uint32_t rawDetailVal = 1u;
        QVERIFY(!rfb1FindTag(snapLegacyOff, 0x0015u));
        QVERIFY(rfb1FindTag(snapLegacyOff, 0x000Bu, &rawDetailVal));
        QCOMPARE(rawDetailVal, 0u);

        // Verify SessionCommitTracker falls back to FullSnapshot when leaving Capture Sharpening v2.
        sony2fuji_session* session = nullptr;
        QCOMPARE(sony2fuji_session_create(&session), SONY2FUJI_STATUS_OK);
        QVERIFY(session != nullptr);
        rawlab::SessionCommitTracker tracker;
        QCOMPARE(tracker.commit(session, v2Params), SONY2FUJI_STATUS_OK);
        QCOMPARE(tracker.fullSnapshotCount(), static_cast<uint64_t>(1u));
        QCOMPARE(tracker.commit(session, legacyParams), SONY2FUJI_STATUS_OK);
        QCOMPARE(tracker.fullSnapshotCount(), static_cast<uint64_t>(2u));
        QCOMPARE(tracker.incrementalPatchCount(), static_cast<uint64_t>(0u));
        sony2fuji_session_destroy(session);

        // 2. Canonical recipe JSON validation through lutools C ABI.
        rawlab::CatalogRepository catalog;
        catalog.reload();
        rawlab::DarkroomState state{};
        state.params = v2Params;
        state.params.sharpening = 0.65f;
        state.params.sharpenV2.luminanceV2 = true;
        state.params.sharpenV2.radius = 1.4f;
        state.params.sharpenV2.detail = 42.0f;
        state.params.sharpenV2.masking = 35.0f;
        state.params.chromaDenoise = 1;
        state.params.rawNoiseReduction = 1;
        state.params.waveletDenoise.enabled = true;
        state.params.waveletDenoise.luma = 12.0f;
        state.params.waveletDenoise.chroma = 54.0f;
        state.params.waveletDenoise.coarse = 60.0f;
        state.params.effects.clarity = 28.0f;
        state.params.effects.dehaze = 14.0f;
        state.params.effects.texture = 20.0f;
        state.params.effects.vignetteAmount = -35.0f;
        state.params.effects.vignetteMidpoint = 42.0f;
        state.params.effects.vignetteRoundness = -15.0f;
        state.params.effects.vignetteFeather = 62.0f;
        state.params.effects.vignetteHighlights = 25.0f;
        state.params.effects.grainAmount = 32.0f;
        state.params.effects.applyGrainFormatPreset(1u);
        state.params.effects.grainToneCurve = 1u;
        state.params.effects.halationAmount = 24.0f;
        state.params.effects.halationThreshold = 70.0f;
        state.params.effects.halationRadius = 40.0f;
        state.params.effects.halationHue = -10.0f;
        state.params.effects.bloomAmount = 18.0f;
        state.params.effects.bloomThreshold = 66.0f;
        state.params.effects.bloomRadius = 45.0f;

        rawlab::ExportOptions valExportOpts{};
        valExportOpts.outputPath = QDir(tempDir.path()).filePath(QStringLiteral("validate_v27.tif"));
        valExportOpts.format = rawlab::ExportOptions::Format::Tiff16;
        valExportOpts.colorSpace = static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_SRGB);
        const std::string recipeJson = rawlab::buildCanonicalEditStateJson(state, catalog, false, dngPath, &valExportOpts);
        QVERIFY(!recipeJson.empty());
        sony2fuji_blob errBlob{};
        const sony2fuji_status valStatus = sony2fuji_edit_recipe_validate_json(recipeJson.c_str(), &errBlob);
        QVERIFY2(
            valStatus == SONY2FUJI_STATUS_OK,
            errBlob.data != nullptr ? std::string(reinterpret_cast<const char*>(errBlob.data), errBlob.size_bytes).c_str() : "recipe validate failed"
        );
        if (errBlob.data != nullptr) {
            sony2fuji_release_blob(&errBlob);
        }

        // 3. EditStoreBridge lossless round-trip in edits.db + edits.json.
        rawlab::EditStoreBridge store;
        store.setDataDir(tempDir.path());
        QString saveErr;
        QVERIFY2(store.savePhotoEdit(dngPath, state, false, &saveErr), qPrintable(saveErr));

        rawlab::DarkroomState loaded{};
        QVERIFY(store.loadPhotoEdit(dngPath, catalog, loaded));
        QCOMPARE(loaded.params.captureSharpening, state.params.captureSharpening);
        QCOMPARE(loaded.params.sharpenV2, state.params.sharpenV2);
        QCOMPARE(loaded.params.waveletDenoise, state.params.waveletDenoise);
        QCOMPARE(loaded.params.effects, state.params.effects);
        QCOMPARE(loaded.params.chromaDenoise, 1);
        QCOMPARE(loaded.params.rawNoiseReduction, 1);

        // Verify Master Recipe + resetAtmosphere/resetGrain does not re-inject recipe effects into canonical JSON.
        rawlab::DarkroomState recipeResetState{};
        recipeResetState.lookKind = QStringLiteral("recipe");
        recipeResetState.lookId = QStringLiteral("hamada_daylight_v2");
        recipeResetState.masterRecipeSettingsVersion = 5;
        const std::string resetRecipeJson = rawlab::buildCanonicalEditStateJson(
            recipeResetState, catalog, false, dngPath, nullptr
        );
        const QJsonObject resetRecipeObj = QJsonDocument::fromJson(
            QByteArray(resetRecipeJson.data(), static_cast<qsizetype>(resetRecipeJson.size()))
        ).object();
        QVERIFY(!resetRecipeObj.value(QStringLiteral("edits")).toObject().contains(QStringLiteral("effects")));

        // Verify Canonical V2 record containing lutID + sharpening round-trips without LegacyIOSV1 100x corruption.
        {
            QTemporaryDir v2Dir;
            QVERIFY(v2Dir.isValid());
            rawlab::EditStoreBridge v2Store;
            v2Store.setDataDir(v2Dir.path());
            rawlab::DarkroomState v2Rec{};
            v2Rec.params.sharpening = 0.65f;
            v2Rec.preservedSettings.insert(QStringLiteral("lutID"), QStringLiteral("RawLab_look_2383_sRGB_v1"));
            v2Rec.preservedSettings.insert(QStringLiteral("lutStrength"), 1.0);
            QString v2Err;
            QVERIFY2(v2Store.savePhotoEdit(dngPath, v2Rec, false, &v2Err), qPrintable(v2Err));
            rawlab::DarkroomState v2Reloaded{};
            QVERIFY(v2Store.loadPhotoEdit(dngPath, catalog, v2Reloaded));
            QVERIFY(std::abs(v2Reloaded.params.sharpening - 0.65f) < 1e-3f);
            QVERIFY(!v2Reloaded.preservedSettings.contains(QStringLiteral("lutID")));
            QVERIFY(!v2Reloaded.preservedSettings.contains(QStringLiteral("lutStrength")));
        }

        // 4. capture_sharpening_defaults.json new-RAW default without polluting edits.db.
        QTemporaryDir cleanDataDir;
        QVERIFY(cleanDataDir.isValid());
        rawlab::CaptureSharpeningDefaults defs{};
        defs.enabled = true;
        defs.radiusMode = QStringLiteral("manual");
        defs.radiusPx = 0.74;
        QVERIFY(defs.save(cleanDataDir.path()));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(cleanDataDir.path());
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.openFile(dngPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.settledEpoch() > 0, 15000);
        QCOMPARE(ctrl.captureSharpeningEnabled(), true);
        QCOMPARE(ctrl.captureSharpeningRadiusMode(), QStringLiteral("manual"));
        QVERIFY(std::abs(ctrl.captureSharpeningRadius() - 0.74) < 1e-4);
        QCOMPARE(ctrl.processingVersion(), 5);
        QCOMPARE(ctrl.waveletEnabled(), rawlab::WaveletDenoiseState::baseline(5u, false, false, false).enabled);
        QVERIFY(!ctrl.hasModifiedAdjustments());
        QVERIFY(ctrl.flushPendingSave());
        rawlab::EditStoreBridge cleanVerifyStore;
        cleanVerifyStore.setDataDir(cleanDataDir.path());
        rawlab::DarkroomState untouchedLoaded{};
        QVERIFY(!cleanVerifyStore.loadPhotoEdit(dngPath, catalog, untouchedLoaded));
        QVERIFY(!QFileInfo::exists(QDir(cleanDataDir.path()).filePath(QStringLiteral("Edits/edits.json"))));
    }

    void testCaptureSharpeningLiveReportAndMaskPreviews() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(tempDir.path());
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.setPreviewLongEdge(128);
        ctrl.openFile(dngPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.settledEpoch() > 0, 15000);

        const QVariantMap rep = ctrl.captureSharpeningReport();
        QVERIFY(ctrl.supportsCaptureSharpening());
        QVERIFY(rep.value(QStringLiteral("valid")).toBool());
        QVERIFY(rep.value(QStringLiteral("applied")).toBool());
        QVERIFY(rep.value(QStringLiteral("appliedSigma")).toDouble() > 0.05);
        QVERIFY(!ctrl.captureSharpeningAutoCaption().isEmpty());

        // Non-Bayer Linear DNG must report supportsCaptureSharpening() == false.
        rawlab::DevelopController linearCtrl;
        linearCtrl.setDataDir(tempDir.path());
        linearCtrl.setAutoSaveTimerEnabled(false);
        linearCtrl.openFile(fixturePath(QStringLiteral("linear-uncompressed.dng")));
        QTRY_VERIFY_WITH_TIMEOUT(linearCtrl.settledEpoch() == linearCtrl.currentParamEpoch() && linearCtrl.settledEpoch() > 0, 15000);
        QVERIFY(!linearCtrl.supportsCaptureSharpening());

        rawlab::RawViewportItem viewport;
        viewport.setSize(QSizeF(256, 192));
        ctrl.attachViewport(&viewport);
        const QImage editedImg = ctrl.latestFrame()->image;
        QVERIFY(!editedImg.isNull());

        // Toggle Capture Sharpening mask preview.
        ctrl.setCaptureSharpeningMaskPreview(true);
        QVERIFY(ctrl.captureSharpeningMaskPreviewActive());
        QTRY_VERIFY_WITH_TIMEOUT(viewport.submittedFrame() != nullptr && viewport.submittedFrame()->isMaskPreview, 10000);
        const QImage csMaskImg = viewport.submittedFrame()->image;
        QVERIFY(!csMaskImg.isNull());
        QVERIFY(imageMeanAbsDiff(csMaskImg, editedImg) > 2.0);

        // Switch to Sharpen v2 mask preview (must wait for new paramEpoch, not stale CS mask!).
        ctrl.setSharpenV2Masking(45.0, false);
        const uint64_t sharpenMaskEpoch = ctrl.currentParamEpoch();
        ctrl.setSharpenMaskPreview(true);
        QVERIFY(ctrl.sharpenMaskPreviewActive());
        QVERIFY(!ctrl.captureSharpeningMaskPreviewActive());
        QTRY_VERIFY_WITH_TIMEOUT(
            viewport.submittedFrame() != nullptr &&
            viewport.submittedFrame()->isMaskPreview &&
            viewport.submittedFrame()->paramEpoch == sharpenMaskEpoch,
            10000
        );
        const QImage sharpenMaskImg = viewport.submittedFrame()->image;
        QVERIFY(!sharpenMaskImg.isNull());
        QVERIFY(imageMeanAbsDiff(sharpenMaskImg, editedImg) > 2.0);
        QVERIFY(imageMeanAbsDiff(sharpenMaskImg, csMaskImg) > 1.0);

        // Turn off mask preview -> restores edited image.
        ctrl.setSharpenMaskPreview(false);
        QVERIFY(!ctrl.sharpenMaskPreviewActive());
        QVERIFY(viewport.submittedFrame() != nullptr && !viewport.submittedFrame()->isMaskPreview);

        // v4 -> v3 -> v4 must restore baseline Capture Sharpening without marking it modified.
        ctrl.resetAdjustments();
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);
        QVERIFY(!ctrl.captureSharpeningModified());
        ctrl.setProcessingVersion(3);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);
        QVERIFY(!ctrl.captureSharpeningModified());
        ctrl.setProcessingVersion(4);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);
        QVERIFY(!ctrl.captureSharpeningModified());
    }

    void testDetailEffectsPixelDeltasAndCliParity() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(tempDir.path());
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.setPreviewLongEdge(128);
        ctrl.openFile(dngPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.settledEpoch() > 0, 15000);
        const QImage neutralImg = ctrl.latestFrame()->image;
        QVERIFY(!neutralImg.isNull());

        // Apply Detail + Effects stack.
        ctrl.setSharpening(0.75, false);
        ctrl.setSharpenV2Radius(1.2, false);
        ctrl.setSharpenV2Detail(35.0, false);
        ctrl.setWaveletEnabled(true);
        ctrl.setWaveletLuma(15.0, false);
        ctrl.setClarity(35.0, false);
        ctrl.setDehaze(18.0, false);
        ctrl.setTexture(25.0, false);
        ctrl.setVignetteAmount(-40.0, false);
        ctrl.setGrainFormatPreset(1);
        ctrl.setGrainAmount(25.0, false);
        ctrl.setHalationAmount(28.0, false);
        ctrl.setBloomAmount(22.0, false);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);

        const QImage editedImg = ctrl.latestFrame()->image;
        QVERIFY(!editedImg.isNull());
        QCOMPARE(editedImg.size(), neutralImg.size());
        const double deltaVsNeutral = imageMeanAbsDiff(editedImg, neutralImg);
        QVERIFY2(deltaVsNeutral > 3.0, qPrintable(QStringLiteral("Expected visible Detail+Effects delta, got %1").arg(deltaVsNeutral)));

        // Export via CLI using canonical recipe JSON and assert <= 2.0 DN parity.
        const QString cliOut = QDir(tempDir.path()).filePath(QStringLiteral("cli_out.png"));
        const std::string baseRecipeJson = rawlab::buildCanonicalEditStateJson(
            ctrl.darkroomState(), ctrl.catalog(), false, dngPath, nullptr
        );
        QVERIFY(!baseRecipeJson.empty());
        QJsonObject recipeObj = QJsonDocument::fromJson(
            QByteArray(baseRecipeJson.data(), static_cast<qsizetype>(baseRecipeJson.size()))
        ).object();
        recipeObj.insert(QStringLiteral("output"), QJsonObject{
            {QStringLiteral("path"), cliOut},
            {QStringLiteral("format"), QStringLiteral("png")},
            {QStringLiteral("color_space"), QStringLiteral("srgb")}
        });
        const QByteArray recipeBytes = QJsonDocument(recipeObj).toJson(QJsonDocument::Compact);
        const QString recipeFile = QDir(tempDir.path()).filePath(QStringLiteral("recipe.json"));
        {
            QFile f(recipeFile);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(recipeBytes);
        }
        QProcess proc;
        proc.start(cliBinaryPath(), {
            QStringLiteral("--recipe"), recipeFile, QStringLiteral("--json")
        });
        QVERIFY2(proc.waitForFinished(30000), "sony2fuji CLI timed out");
        QVERIFY2(proc.exitCode() == 0, (proc.readAllStandardOutput() + proc.readAllStandardError()).constData());

        const QImage cliImg(cliOut);
        QVERIFY(!cliImg.isNull());
        QCOMPARE(cliImg.size(), editedImg.size());
        const double parityDiff = imageMeanAbsDiff(editedImg, cliImg);
        QVERIFY2(parityDiff <= 2.0, qPrintable(QStringLiteral("Expected <= 2.0 DN CLI parity, got %1").arg(parityDiff)));
    }

    void testProgressiveStage1WarmLruAndPrefetch() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString photoDir = QDir(tempDir.path()).filePath(QStringLiteral("photos"));
        QVERIFY(QDir().mkpath(photoDir));
        const QString rawA = QDir(photoDir).filePath(QStringLiteral("01_bayer.dng"));
        const QString rawB = QDir(photoDir).filePath(QStringLiteral("02_linear.dng"));
        const QString rasterC = QDir(photoDir).filePath(QStringLiteral("03_raster.png"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), rawA));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("linear-uncompressed.dng")), rawB));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("golden-raster.png")), rasterC));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(QDir(tempDir.path()).filePath(QStringLiteral("data")));
        ctrl.setAutoSaveTimerEnabled(false);

        int stage1Count = 0;
        bool stage1HadInvalidCsReport = true;
        QObject::connect(&ctrl, &rawlab::DevelopController::progressiveStage1Ready, &ctrl, [&]() {
            ++stage1Count;
            if (ctrl.captureSharpeningReport().value(QStringLiteral("valid")).toBool()) {
                stage1HadInvalidCsReport = false;
            }
        });

        // Cold Bayer RAW open emits Stage-1 then Stage-2 exact.
        ctrl.openDirectory(photoDir);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.settledEpoch() > 0, 15000);
        QVERIFY2(stage1Count >= 1, "Cold non-X3F RAW open should emit Stage-1 preview first");
        QVERIFY2(stage1HadInvalidCsReport, "Stage-1 half-size preview must suppress Capture Sharpening report");
        QVERIFY(!ctrl.latestFrame()->isProgressiveStage1);
        QVERIFY(ctrl.captureSharpeningReport().value(QStringLiteral("valid")).toBool());

        // Trigger adjacent prefetch for rawB -> populates warm standby LRU.
        QCOMPARE(ctrl.pickAdjacentPrefetchCandidate(), rawB);
        ctrl.triggerAdjacentPrefetchNow();
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.worker().prefetchCompletedCount() >= 1, 15000);
        QVERIFY(ctrl.worker().warmStandbyCount() >= 1);

        // Switching to warm-prefetched rawB skips Stage-1 and parks rawA.
        const int stage1BeforeWarmSwitch = stage1Count;
        ctrl.openFolderPhoto(1);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);
        QCOMPARE(stage1Count, stage1BeforeWarmSwitch);
        QVERIFY(ctrl.worker().warmSessionHitCount() >= 1);
        QVERIFY(ctrl.worker().warmStandbyCount() >= 1);

        // Switching back to parked rawA also hits warm LRU and skips Stage-1.
        ctrl.openFolderPhoto(0);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);
        QCOMPARE(stage1Count, stage1BeforeWarmSwitch);

        // Raster photo skips Stage-1 and releases raster cache immediately when leaving.
        ctrl.openFolderPhoto(2);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);
        QCOMPARE(stage1Count, stage1BeforeWarmSwitch);
        QVERIFY(ctrl.worker().cachedRasterBytes() > 0);

        ctrl.openFolderPhoto(0);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);
        QCOMPARE(ctrl.worker().cachedRasterBytes(), static_cast<size_t>(0));
    }

    void testActualSizeDetailRoiAndStrictInvalidation() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = QDir(tempDir.path()).filePath(QStringLiteral("data"));
        const QString rasterPath = QDir(tempDir.path()).filePath(QStringLiteral("checker_1024x768.png"));
        QVERIFY(makeCheckerRaster(1024, 768).save(rasterPath, "PNG"));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.setPreviewLongEdge(256);

        rawlab::RawViewportItem viewport;
        viewport.setSize(QSizeF(512, 384));
        ctrl.attachViewport(&viewport);

        // 1. Raster 1:1 ROI + PR #1045 strict invalidation on parameter edit.
        ctrl.openFile(rasterPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.settledEpoch() > 0, 15000);
        QCOMPARE(ctrl.nativeWidth(), 1024);
        QCOMPARE(ctrl.nativeHeight(), 768);
        QCOMPARE(ctrl.imageWidth(), 256);
        QVERIFY(std::abs(viewport.effectiveFitScale() - 0.5) < 1e-3);

        ctrl.setActualSize();
        QCOMPARE(ctrl.fitMode(), false);
        QVERIFY(std::abs(ctrl.zoomScale() - 1.0) < 1e-6);
        ctrl.requestDetailRoiNow();
        QTRY_VERIFY_WITH_TIMEOUT(viewport.hasDetailRoi(), 10000);
        QCOMPARE(viewport.detailRoiParamEpoch(), ctrl.currentParamEpoch());

        // Mutate exposure -> stale ROI must clear immediately (PR #1045).
        ctrl.setExposureEv(0.65, false);
        QVERIFY(!viewport.hasDetailRoi());
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);
        ctrl.requestDetailRoiNow();
        QTRY_VERIFY_WITH_TIMEOUT(viewport.hasDetailRoi(), 10000);
        QCOMPARE(viewport.detailRoiParamEpoch(), ctrl.currentParamEpoch());

        // Before compare + release must NOT break subsequent 1:1 DetailRoi (epoch parity).
        ctrl.setComparingBefore(true);
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);
        QVERIFY(!viewport.hasDetailRoi());
        ctrl.setComparingBefore(false);
        ctrl.requestDetailRoiNow();
        QTRY_VERIFY_WITH_TIMEOUT(viewport.hasDetailRoi(), 10000);
        QCOMPARE(viewport.detailRoiParamEpoch(), ctrl.currentParamEpoch());

        // Zooming out below 1:1 threshold (while still fitMode==false) must clear stale ROI.
        ctrl.setZoomScale(0.20);
        ctrl.requestDetailRoiNow();
        QVERIFY(!viewport.hasDetailRoi());

        // 2. RAW 1:1 ROI + external edits.db hot-reload invalidation.
        const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        ctrl.setPreviewLongEdge(64);
        ctrl.openFile(dngPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() == ctrl.currentParamEpoch(), 15000);
        QCOMPARE(ctrl.nativeWidth(), 128);
        QCOMPARE(ctrl.imageWidth(), 64);

        ctrl.setActualSize();
        ctrl.requestDetailRoiNow();
        QTRY_VERIFY_WITH_TIMEOUT(viewport.hasDetailRoi(), 10000);
        const uint64_t roiEpochBeforeReload = viewport.detailRoiParamEpoch();

        // Write external edit via separate EditStoreBridge and trigger hot-reload.
        rawlab::EditStoreBridge externalStore;
        externalStore.setDataDir(dataDir);
        rawlab::DarkroomState extState = ctrl.darkroomState();
        extState.params.effects.clarity = 45.0f;
        QString extErr;
        QVERIFY2(externalStore.savePhotoEdit(dngPath, extState, false, &extErr), qPrintable(extErr));
        ctrl.checkExternalStoreNow();
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(ctrl.clarity() - 45.0) < 1e-3, 10000);
        QVERIFY(!viewport.hasDetailRoi() || viewport.detailRoiParamEpoch() != roiEpochBeforeReload);
    }

    void testHifSupportAndQmlPanelsSixLocaleAudit() {
        // 1. WorkspaceFolderModel supports *.hif.
        QVERIFY(rawlab::WorkspaceFolderModel::supportedPhotoFilters().contains(QStringLiteral("*.hif")));
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString hifPath = QDir(tempDir.path()).filePath(QStringLiteral("DSC00001.HIF"));
        {
            QFile f(hifPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("hif-placeholder", 15);
        }
        rawlab::WorkspaceFolderModel model;
        model.setDataDir(QDir(tempDir.path()).filePath(QStringLiteral("data")));
        model.addRootFolder(tempDir.path());
        QVERIFY(model.photoPaths().contains(QFileInfo(hifPath).canonicalFilePath()));

        // 2. Load Main.qml and verify Detail & Effects tabs and 6-locale fallback coverage.
        QQuickStyle::setStyle(QStringLiteral("Basic"));
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QQmlApplicationEngine engine;
        QList<QQmlError> warnings;
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, [&](const QList<QQmlError>& errs) {
            warnings.append(errs);
        });
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load");
        QVERIFY2(warnings.isEmpty(), warnings.isEmpty() ? "" : qPrintable(warnings.first().toString()));

        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        QVERIFY(window != nullptr);
        auto* controller = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(controller != nullptr);
        controller->setDataDir(QDir(tempDir.path()).filePath(QStringLiteral("qml_data")));
        controller->setAutoSaveTimerEnabled(false);
        controller->openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() == controller->currentParamEpoch() && controller->settledEpoch() > 0, 15000);

        auto* inspector = window->findChild<QQuickItem*>(QStringLiteral("inspectorDock"));
        QVERIFY(inspector != nullptr);
        QCoreApplication::processEvents();
        std::function<QQuickItem*(QQuickItem*, const QString&)> findQuickItem =
            [&](QQuickItem* item, const QString& name) -> QQuickItem* {
                if (!item) return nullptr;
                if (item->objectName() == name) return item;
                for (QQuickItem* child : item->childItems()) {
                    if (QQuickItem* hit = findQuickItem(child, name)) return hit;
                }
                return nullptr;
            };
        QVERIFY(findQuickItem(inspector, QStringLiteral("inspectorTab_detail")) != nullptr);
        QVERIFY(findQuickItem(inspector, QStringLiteral("inspectorTab_effects")) != nullptr);

        inspector->setProperty("activeGroup", QStringLiteral("detail"));
        QCoreApplication::processEvents();
        QVERIFY(inspector->findChild<QQuickItem*>(QStringLiteral("captureSharpeningCard")) != nullptr);
        QVERIFY(inspector->findChild<QQuickItem*>(QStringLiteral("creativeSharpeningCard")) != nullptr);
        QVERIFY(inspector->findChild<QQuickItem*>(QStringLiteral("denoiseCard")) != nullptr);

        inspector->setProperty("activeGroup", QStringLiteral("effects"));
        QCoreApplication::processEvents();
        QVERIFY(inspector->findChild<QQuickItem*>(QStringLiteral("atmosphereCard")) != nullptr);
        QVERIFY(inspector->findChild<QQuickItem*>(QStringLiteral("vignetteCard")) != nullptr);
        QVERIFY(inspector->findChild<QQuickItem*>(QStringLiteral("grainCard")) != nullptr);
        QVERIFY(inspector->findChild<QQuickItem*>(QStringLiteral("opticsCard")) != nullptr);

        // Verify English translations resolve without leaking CJK characters.
        const QStringList spotKeys = {
            QStringLiteral("捕获锐化"), QStringLiteral("创意锐化"), QStringLiteral("降噪"),
            QStringLiteral("氛围"), QStringLiteral("暗角"), QStringLiteral("胶片颗粒"),
            QStringLiteral("光晕"), QStringLiteral("辉光"), QStringLiteral("放大至 1:1"),
            QStringLiteral("抗振铃保护"), QStringLiteral("边角增强"), QStringLiteral("锐化蒙版预览")
        };
        for (const QString& key : spotKeys) {
            const QString en = controller->trKey(key);
            QVERIFY2(en != key, qPrintable(QStringLiteral("Untranslated key in en_US: %1").arg(key)));
        }
        QLocale::setDefault(QLocale::system());
    }

    void testProcessingV5WireRecipeAndPersistence() {
        static_assert(rawlab::kDefaultProcessingVersion == static_cast<uint32_t>(SONY2FUJI_PROCESSING_BASIC_V5));
        static_assert(rawlab::kUnversionedRecordProcessingVersion == static_cast<uint32_t>(SONY2FUJI_PROCESSING_FRONTEND_V4));
        static_assert(rawlab::kMaxProcessingVersion == static_cast<uint32_t>(SONY2FUJI_PROCESSING_BASIC_V5));
        static_assert(rawlab::supportsRawFrontEndV4(4u));
        static_assert(rawlab::supportsRawFrontEndV4(5u));
        static_assert(!rawlab::supportsRawFrontEndV4(3u));

        rawlab::SdrDevelopParams defaults{};
        QCOMPARE(defaults.processingVersion, 5u);

        // 默认版本变了，已有记录不能跟着变：没写版本号的按 4，写了的按原值。
        const rawlab::CatalogRepository emptyCatalog;
        const auto recordVersion = [&](const QByteArray& settingsJson) {
            const QJsonObject record{{QStringLiteral("state"), QJsonObject{
                {QStringLiteral("filmID"), QString()},
                {QStringLiteral("settings"), QJsonDocument::fromJson(settingsJson).object()}}}};
            rawlab::DarkroomState parsed{};
            rawlab::EditStoreBridge::parseRecordJsonIntoState(record, emptyCatalog, parsed);
            return parsed.params.processingVersion;
        };
        QCOMPARE(recordVersion(R"({"exposure":0.5})"), 4u);
        QCOMPARE(recordVersion(R"({"exposure":0.5,"processing":{"family":"rawlab"}})"), 4u);
        for (uint32_t version = 1u; version <= 5u; ++version) {
            QCOMPARE(recordVersion(QByteArray(R"({"processing":{"family":"rawlab","version":)") +
                                   QByteArray::number(version) + "}}"), version);
        }

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(QFileInfo::exists(dngPath));

        rawlab::SdrDevelopParams v5Params{};
        v5Params.processingVersion = 5u;
        v5Params.captureSharpening = rawlab::CaptureSharpeningSettings::autoDefault();
        v5Params.captureSharpening.radiusMode = rawlab::CaptureSharpeningRadiusMode::Manual;
        v5Params.captureSharpening.radius = 0.92;
        v5Params.rawDetail = true;

        const auto snapV5 = rawlab::encodeFullSnapshot(v5Params);
        uint32_t pv = 0u, schema = 0u;
        QVERIFY(rfb1FindTag(snapV5, static_cast<uint16_t>(rawlab::Rfb1Tag::ProcessingVersion), &pv));
        QCOMPARE(pv, 5u);
        QVERIFY(rfb1FindTag(snapV5, static_cast<uint16_t>(rawlab::Rfb1Tag::SchemaVersion), &schema));
        QCOMPARE(schema, 27u);

        rawlab::DarkroomState state{};
        state.params = v5Params;
        rawlab::CatalogRepository catalog;
        const QByteArray recipeUtf8 = QByteArray::fromStdString(
            rawlab::buildSessionEditStateJson(state, catalog, false, dngPath, nullptr));
        const QJsonObject recipeObj = QJsonDocument::fromJson(recipeUtf8).object();
        QCOMPARE(recipeObj.value(QStringLiteral("processing")).toObject().value(QStringLiteral("version")).toInt(), 5);
        QVERIFY(recipeObj.value(QStringLiteral("edits")).toObject().contains(QStringLiteral("capture_sharpening")));

        rawlab::EditStoreBridge store;
        store.setDataDir(tempDir.path());
        QString err;
        QVERIFY2(store.savePhotoEdit(dngPath, state, false, &err), qPrintable(err));
        rawlab::DarkroomState loaded{};
        QVERIFY(store.loadPhotoEdit(dngPath, catalog, loaded));
        QCOMPARE(loaded.params.processingVersion, 5u);
        QCOMPARE(loaded.params.captureSharpening.radiusMode, rawlab::CaptureSharpeningRadiusMode::Manual);
    }

    void testNewRawDefaultColorNoiseBaselineResetAndLegacyRoundtrip() {
        const auto legacy = rawlab::WaveletDenoiseState::legacyDefault();
        QVERIFY(!legacy.enabled);
        QCOMPARE(legacy.luma, 0.0f);
        QCOMPARE(legacy.chroma, 46.0f);
        QCOMPARE(legacy.coarse, 50.0f);

        const auto newRaw = rawlab::WaveletDenoiseState::newRawDefault(true);
        QVERIFY(newRaw.enabled);
        QCOMPARE(newRaw.luma, 0.0f);
        QCOMPARE(newRaw.chroma, 10.0f);
        QCOMPARE(newRaw.coarse, 0.0f);
        QCOMPARE(rawlab::WaveletDenoiseState::newRawDefault(false), legacy);

        // Version 1..4 NEVER get default wavelet denoise.
        for (uint32_t v = 1u; v <= 4u; ++v) {
            QCOMPARE(rawlab::WaveletDenoiseState::baseline(v, false, false, false, true), legacy);
        }

        // Version 5 ordinary SDR RAW gets (true, 0, 10, 0); raster, X3F, HDR, and unavailable builds stay off.
        QCOMPARE(rawlab::WaveletDenoiseState::baseline(5u, false, false, false, true), newRaw);
        QCOMPARE(rawlab::WaveletDenoiseState::baseline(5u, true, false, false, true), legacy);
        QCOMPARE(rawlab::WaveletDenoiseState::baseline(5u, false, true, false, true), legacy);
        QCOMPARE(rawlab::WaveletDenoiseState::baseline(5u, false, false, true, true), legacy);
        QCOMPARE(rawlab::WaveletDenoiseState::baseline(5u, false, false, false, false), legacy);

        // Neutrality follows processingVersion: untouched v5 RAW is neutral; v5 detail->OFF (false,0,46,50) is NOT neutral.
        rawlab::DarkroomState untouchedV5{};
        untouchedV5.params.processingVersion = 5u;
        untouchedV5.params.waveletDenoise = newRaw;
        QVERIFY(untouchedV5.isNeutral());

        rawlab::DarkroomState v5DetailOff = untouchedV5;
        v5DetailOff.params.waveletDenoise = legacy;
        QVERIFY(!v5DetailOff.isNeutral());
        v5DetailOff.params.exposureEv = 0.5f;
        v5DetailOff.params.exposureEv = 0.0f;
        QVERIFY(!v5DetailOff.isNeutral());

        // v4 -> v5 upgrade keeps existing OFF value; switching back to v4 treats OFF as neutral.
        rawlab::DarkroomState v4Off{};
        v4Off.params.processingVersion = 4u;
        v4Off.params.waveletDenoise = legacy;
        QVERIFY(v4Off.isNeutral());
        v4Off.params.processingVersion = 5u;
        QCOMPARE(v4Off.params.waveletDenoise, legacy);
        QVERIFY(!v4Off.isNeutral());
        v4Off.params.processingVersion = 4u;
        QVERIFY(v4Off.isNeutral());

        // v5 edit store persistence writes all 4 wavelet fields even when OFF (false,0,46,50) and reopens OFF.
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(QFileInfo::exists(dngPath));
        rawlab::CatalogRepository catalog;
        rawlab::EditStoreBridge store;
        store.setDataDir(tempDir.path());
        QString err;
        QVERIFY2(store.savePhotoEdit(dngPath, v5DetailOff, false, &err), qPrintable(err));
        rawlab::DarkroomState reloaded{};
        QVERIFY(store.loadPhotoEdit(dngPath, catalog, reloaded));
        QCOMPARE(reloaded.params.processingVersion, 5u);
        QCOMPARE(reloaded.params.waveletDenoise, legacy);

        // Transfer capture omits baseline wavelet on untouched v5 RAW, includes OFF on v5 detail->OFF,
        // and apply skips writing wavelet onto JPG/TIFF/X3F targets.
        rawlab::DarkroomState v5ExpOnly = untouchedV5;
        v5ExpOnly.params.exposureEv = 0.5f;
        QJsonObject expPayload;
        QVERIFY2(rawlab::AdjustmentTransferBridge::captureTransferPayload(
            v5ExpOnly, catalog, false, dngPath, rawlab::TransferModuleScope::copyDefault(), expPayload, &err), qPrintable(err));
        QVERIFY(!expPayload.value(QStringLiteral("values")).toObject().contains(QStringLiteral("detail.denoise.wavelet")));

        QJsonObject offPayload;
        QVERIFY2(rawlab::AdjustmentTransferBridge::captureTransferPayload(
            v5DetailOff, catalog, false, dngPath, rawlab::TransferModuleScope::copyDefault(), offPayload, &err), qPrintable(err));
        QVERIFY(offPayload.value(QStringLiteral("values")).toObject().contains(QStringLiteral("detail.denoise.wavelet")));
        QCOMPARE(offPayload.value(QStringLiteral("values")).toObject().value(QStringLiteral("detail.denoise.wavelet")).toObject().value(QStringLiteral("enabled")).toBool(true), false);

        rawlab::DarkroomState customWaveletSrc = untouchedV5;
        customWaveletSrc.params.waveletDenoise = rawlab::WaveletDenoiseState{true, 10.0f, 72.0f, 100.0f};
        QJsonObject wavPayload;
        QVERIFY2(rawlab::AdjustmentTransferBridge::captureTransferPayload(
            customWaveletSrc, catalog, false, dngPath, rawlab::TransferModuleScope::copyDefault(), wavPayload, &err), qPrintable(err));
        QVERIFY(wavPayload.value(QStringLiteral("values")).toObject().contains(QStringLiteral("detail.denoise.wavelet")));

        rawlab::DarkroomState jpgTarget{};
        jpgTarget.params.rasterInput = true;
        rawlab::DarkroomState jpgNext{};
        bool jpgChanged = false;
        QVERIFY2(rawlab::AdjustmentTransferBridge::prepareAndApplyTransfer(
            wavPayload, jpgTarget, catalog, true, false, QStringLiteral("target.jpg"), std::nullopt, jpgNext, jpgChanged, &err), qPrintable(err));
        QCOMPARE(jpgNext.params.waveletDenoise, legacy);

        rawlab::DarkroomState x3fTarget{};
        x3fTarget.params.x3fInput = true;
        rawlab::DarkroomState x3fNext{};
        bool x3fChanged = false;
        QVERIFY2(rawlab::AdjustmentTransferBridge::prepareAndApplyTransfer(
            wavPayload, x3fTarget, catalog, false, true, QStringLiteral("target.x3f"), std::nullopt, x3fNext, x3fChanged, &err), qPrintable(err));
        QCOMPARE(x3fNext.params.waveletDenoise, legacy);
    }

    void testLightDenoiseDisplayPresetWireCustom() {
        rawlab::WaveletDenoiseState wav{};
        wav.applyPreset(QStringLiteral("light"));
        QVERIFY(wav.enabled);
        QCOMPARE(wav.luma, 0.0f);
        QCOMPARE(wav.chroma, 10.0f);
        QCOMPARE(wav.coarse, 0.0f);
        QCOMPARE(wav.displayPresetName(), QStringLiteral("light"));
        // Wire/serialized preset name MUST stay "custom".
        QCOMPARE(wav.presetName(), QStringLiteral("custom"));

        // Persisted edit store record and transfer payload keep preset="custom"; reload still displays "light".
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(QFileInfo::exists(dngPath));
        rawlab::CatalogRepository catalog;
        rawlab::DarkroomState state{};
        state.params.processingVersion = 4u;
        state.params.waveletDenoise = wav;
        rawlab::EditStoreBridge store;
        store.setDataDir(tempDir.path());
        QString err;
        QVERIFY2(store.savePhotoEdit(dngPath, state, false, &err), qPrintable(err));
        rawlab::DarkroomState reloaded{};
        QVERIFY(store.loadPhotoEdit(dngPath, catalog, reloaded));
        QCOMPARE(reloaded.params.waveletDenoise.presetName(), QStringLiteral("custom"));
        QCOMPARE(reloaded.params.waveletDenoise.displayPresetName(), QStringLiteral("light"));

        QJsonObject payload;
        QVERIFY2(rawlab::AdjustmentTransferBridge::captureTransferPayload(
            state, catalog, false, dngPath, rawlab::TransferModuleScope::copyDefault(), payload, &err), qPrintable(err));
        QCOMPARE(payload.value(QStringLiteral("values")).toObject().value(QStringLiteral("detail.denoise.wavelet")).toObject().value(QStringLiteral("preset")).toString(),
                 QStringLiteral("custom"));

        // Tweaking any slider turns displayPresetName into "custom"; detail and clean stay unchanged.
        auto t1 = wav; t1.luma = 1.0f; QCOMPARE(t1.displayPresetName(), QStringLiteral("custom"));
        auto t2 = wav; t2.chroma = 11.0f; QCOMPARE(t2.displayPresetName(), QStringLiteral("custom"));
        auto t3 = wav; t3.coarse = 1.0f; QCOMPARE(t3.displayPresetName(), QStringLiteral("custom"));
        rawlab::WaveletDenoiseState d{}; d.applyPreset(QStringLiteral("detail"));
        QCOMPARE(d.displayPresetName(), QStringLiteral("detail"));
        QCOMPARE(d.presetName(), QStringLiteral("detail"));
        rawlab::WaveletDenoiseState c{}; c.applyPreset(QStringLiteral("clean"));
        QCOMPARE(c.displayPresetName(), QStringLiteral("clean"));
        QCOMPARE(c.presetName(), QStringLiteral("clean"));
    }
};

QTEST_MAIN(DetailEffectsPerfTests)
#include "detail_effects_perf_tests.moc"
