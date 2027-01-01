#include "Agent/AgentParameterMapper.h"
#include "Bridge/CatalogModels.h"
#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/Recipes/MasterRecipeHelpers.h"
#include "Bridge/Workflow/AdjustmentTransferBridge.h"
#include "Bridge/Workflow/PresetStoreBridge.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <cmath>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

QString fixturePath(const QString& name) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT)).filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(name));
}

QImage makeColorChart(int w = 160, int h = 120) {
    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int r = std::clamp(30 + (x * 195) / std::max(1, w - 1), 0, 255);
            const int g = std::clamp(40 + (y * 170) / std::max(1, h - 1), 0, 255);
            const int b = std::clamp(210 - ((x + y) * 160) / std::max(1, w + h - 2), 0, 255);
            img.setPixelColor(x, y, QColor(r, g, b));
        }
    }
    return img;
}

double imageMeanAbsDiff(const QImage& a, const QImage& b) {
    if (a.isNull() || b.isNull() || a.size() != b.size()) return -1.0;
    const QImage ca = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage cb = b.convertToFormat(QImage::Format_RGBA8888);
    double sum = 0.0;
    const int n = ca.width() * ca.height();
    for (int y = 0; y < ca.height(); ++y) {
        const uchar* pa = ca.constScanLine(y);
        const uchar* pb = cb.constScanLine(y);
        for (int x = 0; x < ca.width(); ++x) {
            sum += std::abs(int(pa[x * 4 + 0]) - int(pb[x * 4 + 0]));
            sum += std::abs(int(pa[x * 4 + 1]) - int(pb[x * 4 + 1]));
            sum += std::abs(int(pa[x * 4 + 2]) - int(pb[x * 4 + 2]));
        }
    }
    return n > 0 ? sum / (3.0 * n) : 0.0;
}

bool waitSettled(rawlab::DevelopController& ctrl, int timeoutMs = 15000) {
    return QTest::qWaitFor([&ctrl] {
        return ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.settledEpoch() > 0u;
    }, timeoutMs);
}

QJsonObject parseJson(const std::string& s) {
    return QJsonDocument::fromJson(QByteArray(s.data(), static_cast<qsizetype>(s.size()))).object();
}

}  // namespace

class MasterRecipeV6Tests : public QObject {
    Q_OBJECT

private slots:
    // Rules 1, 2, 3: Sliders stay on base; recipe apply/switch does not accumulate; strength=0% still allows exposure;
    // cancel clears recipe/overlay/style & keeps base; single base reset keeps recipe; full reset clears all.
    void testBasePreservingApplySwitchStrengthAndCancel() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dng = fixturePath(QStringLiteral("bayer-demosaic.dng"));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(240);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.openFile(dng);
        QVERIFY(waitSettled(ctrl));

        ctrl.setExposureEv(0.65, false);
        ctrl.setWbTempKelvin(5400.0, false);
        ctrl.setWbTint(12.0, false);
        ctrl.setHighlights(-0.25, false);
        ctrl.setShadows(0.30, false);

        auto verifyBaseUnchanged = [&]() {
            QVERIFY(std::abs(ctrl.exposureEv() - 0.65) < 1e-4);
            QCOMPARE(ctrl.wbMode(), static_cast<int>(SONY2FUJI_WB_TEMPERATURE));
            QVERIFY(std::abs(ctrl.wbTempKelvin() - 5400.0) < 0.5);
            QVERIFY(std::abs(ctrl.wbTint() - 12.0) < 1e-3);
            QVERIFY(std::abs(ctrl.highlights() - (-0.25)) < 1e-4);
            QVERIFY(std::abs(ctrl.shadows() - 0.30) < 1e-4);
        };

        // Apply hamada_daylight_v2: writes version 6 + recipeOverlay, base untouched.
        const rawlab::MasterRecipeInfo* hamada = ctrl.catalog().findMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QVERIFY(hamada != nullptr);
        ctrl.applyMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QVERIFY(waitSettled(ctrl));
        verifyBaseUnchanged();
        QCOMPARE(ctrl.darkroomState().masterRecipeSettingsVersion, 6);
        QVERIFY(ctrl.darkroomState().hasActiveRecipeOverlay());
        QCOMPARE(ctrl.darkroomState().recipeOverlay->id, QStringLiteral("hamada_daylight_v2"));
        QVERIFY(std::abs(ctrl.darkroomState().recipeOverlay->exposure - hamada->exposureDelta) < 1e-4);
        QVERIFY(std::abs(ctrl.darkroomState().recipeOverlay->highlights - (-hamada->highlightsDelta / 100.0)) < 1e-4);
        QVERIFY(std::abs(ctrl.darkroomState().recipeOverlay->shadows - (hamada->shadowsDelta / 100.0)) < 1e-4);
        QVERIFY(std::abs(ctrl.darkroomState().recipeOverlay->tint - hamada->tintDelta) < 1e-4);

        // Wire JSON must pass unscaled base values + master_recipe.stacks_base=true (no client double math).
        const QJsonObject wire = parseJson(rawlab::buildSessionEditStateJson(
            ctrl.darkroomState(), ctrl.catalog(), false, dng, nullptr));
        const QJsonObject edits = wire.value(QStringLiteral("edits")).toObject();
        QVERIFY(std::abs(edits.value(QStringLiteral("exposure")).toObject().value(QStringLiteral("ev")).toDouble() - 0.65) < 1e-4);
        QVERIFY(std::abs(edits.value(QStringLiteral("tone")).toObject().value(QStringLiteral("highlights")).toDouble() - 0.25) < 1e-4);
        QVERIFY(std::abs(edits.value(QStringLiteral("tone")).toObject().value(QStringLiteral("shadows")).toDouble() - 0.30) < 1e-4);
        const QJsonObject mr = edits.value(QStringLiteral("master_recipe")).toObject();
        QCOMPARE(mr.value(QStringLiteral("stacks_base")).toBool(), true);
        QVERIFY(std::abs(mr.value(QStringLiteral("exposure_delta_ev")).toDouble() - hamada->exposureDelta) < 1e-4);
        QVERIFY(std::abs(mr.value(QStringLiteral("highlights_delta")).toDouble() - (-hamada->highlightsDelta / 100.0)) < 1e-4);

        // Persist and check edits.db structure.
        QVERIFY(ctrl.flushPendingSave());
        {
            sony2fuji_store* nativeStore = nullptr;
            QCOMPARE(sony2fuji_store_open(ctrl.dataDir().toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &nativeStore), SONY2FUJI_STATUS_OK);
            int32_t found = 0;
            sony2fuji_blob blob{};
            const QString canonDng = QFileInfo(dng).canonicalFilePath();
            QCOMPARE(sony2fuji_edits_get(nativeStore, canonDng.toUtf8().constData(), 0, &found, &blob), SONY2FUJI_STATUS_OK);
            QCOMPARE(found, 1);
            const QJsonObject rec = QJsonDocument::fromJson(
                QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
            ).object();
            sony2fuji_release_blob(&blob);
            sony2fuji_store_close(nativeStore);
            const QJsonObject savedSettings = rec.value(QStringLiteral("state")).toObject().value(QStringLiteral("settings")).toObject();
            QCOMPARE(savedSettings.value(QStringLiteral("masterRecipeSettingsVersion")).toInt(), 6);
            QVERIFY(std::abs(savedSettings.value(QStringLiteral("exposure")).toDouble() - 0.65) < 1e-4);
            QCOMPARE(savedSettings.value(QStringLiteral("recipeOverlay")).toObject().value(QStringLiteral("id")).toString(),
                     QStringLiteral("hamada_daylight_v2"));
        }

        // Continuous switching does not accumulate base values.
        ctrl.applyMasterRecipe(QStringLiteral("takashi_yasui_zen"));
        ctrl.applyMasterRecipe(QStringLiteral("iwona_fairy_tale"));
        QVERIFY(waitSettled(ctrl));
        verifyBaseUnchanged();
        QCOMPARE(ctrl.darkroomState().recipeOverlay->id, QStringLiteral("iwona_fairy_tale"));
        QVERIFY(ctrl.darkroomState().opticalDiffusion.enabled);
        QVERIFY(ctrl.darkroomState().filmEmulsion.enabled);

        // Dragging strength 0% -> 150% -> 0% never moves base sliders; at 0% dragging exposure still renders.
        ctrl.setLookStrength(0.0, false);
        QVERIFY(waitSettled(ctrl));
        verifyBaseUnchanged();
        const QImage atZeroBase065 = ctrl.latestFrame()->resolveCpuImage();
        ctrl.setExposureEv(-0.90, false);
        QVERIFY(waitSettled(ctrl));
        const QImage atZeroBaseNeg090 = ctrl.latestFrame()->resolveCpuImage();
        QVERIFY(imageMeanAbsDiff(atZeroBase065, atZeroBaseNeg090) > 2.0);
        ctrl.setExposureEv(0.65, false);
        ctrl.setLookStrength(1.0, false);
        QVERIFY(waitSettled(ctrl));

        // Resetting a single base slider keeps recipe intact.
        ctrl.setExposureEv(0.0, false);
        QCOMPARE(ctrl.lookKind(), QStringLiteral("recipe"));
        QCOMPARE(ctrl.lookId(), QStringLiteral("iwona_fairy_tale"));
        QVERIFY(ctrl.darkroomState().hasActiveRecipeOverlay());
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-5);
        QVERIFY(std::abs(ctrl.shadows() - 0.30) < 1e-4);

        // Canceling recipe clears overlay and style items (including analog) while preserving remaining base values.
        ctrl.setNeutralLook();
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(ctrl.lookKind(), QStringLiteral("neutral"));
        QVERIFY(!ctrl.darkroomState().recipeOverlay.has_value());
        QVERIFY(std::abs(ctrl.contrast()) < 1e-5);
        QVERIFY(ctrl.darkroomState().opticalDiffusion.isDefault());
        QVERIFY(ctrl.darkroomState().filmEmulsion.isDefault());
        QVERIFY(std::abs(ctrl.wbTempKelvin() - 5400.0) < 0.5);
        QVERIFY(std::abs(ctrl.wbTint() - 12.0) < 1e-3);
        QVERIFY(std::abs(ctrl.highlights() - (-0.25)) < 1e-4);
        QVERIFY(std::abs(ctrl.shadows() - 0.30) < 1e-4);

        // Full reset clears everything.
        ctrl.applyMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        ctrl.resetAdjustments();
        QCOMPARE(ctrl.lookKind(), QStringLiteral("neutral"));
        QVERIFY(!ctrl.darkroomState().recipeOverlay.has_value());
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-5);
        QVERIFY(std::abs(ctrl.highlights()) < 1e-5);
        QVERIFY(std::abs(ctrl.shadows()) < 1e-5);
        QCOMPARE(ctrl.wbMode(), 0);
    }

    // Rule 4: "Apply from Original" button state, QML wiring, tooltip, and single undo step.
    void testApplyFromOriginalButtonAndUndo() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dng = fixturePath(QStringLiteral("bayer-demosaic.dng"));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(200);
        ctrl.setAutoSaveTimerEnabled(false);

        QQmlEngine engine;
        QQmlComponent comp(&engine);
        comp.setData(
            "import QtQuick\nimport RawLabLinux\nLooksPanel { width: 320 }\n",
            QUrl(QStringLiteral("qrc:/test_looks.qml"))
        );
        QVERIFY2(comp.isReady(), qPrintable(comp.errorString()));
        std::unique_ptr<QObject> panel(comp.createWithInitialProperties({
            {QStringLiteral("controller"), QVariant::fromValue(&ctrl)}
        }));
        QVERIFY(panel != nullptr);
        QObject* btn = panel->findChild<QObject*>(QStringLiteral("applyRecipeFromOriginalButton"));
        QVERIFY(btn != nullptr);

        ctrl.openFile(dng);
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(ctrl.canApplyRecipeFromOriginal(), false);
        QCOMPARE(btn->property("enabled").toBool(), false);

        // Recipe on untouched original -> still disabled.
        ctrl.applyMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QCOMPARE(ctrl.canApplyRecipeFromOriginal(), false);
        QCOMPARE(btn->property("enabled").toBool(), false);

        // Non-zero base adjustments -> enabled.
        ctrl.setExposureEv(0.75, false);
        ctrl.setWbTempKelvin(5100.0, false);
        ctrl.setHighlights(-0.30, false);
        ctrl.setShadows(0.25, false);
        QCOMPARE(ctrl.canApplyRecipeFromOriginal(), true);
        QCOMPARE(btn->property("enabled").toBool(), true);

        const int undoBefore = ctrl.undoCount();
        ctrl.applyCurrentRecipeFromOriginal();
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(ctrl.undoCount(), undoBefore + 1);
        QCOMPARE(ctrl.lookKind(), QStringLiteral("recipe"));
        QCOMPARE(ctrl.lookId(), QStringLiteral("hamada_daylight_v2"));
        QVERIFY(ctrl.darkroomState().hasActiveRecipeOverlay());
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-5);
        QVERIFY(std::abs(ctrl.highlights()) < 1e-5);
        QVERIFY(std::abs(ctrl.shadows()) < 1e-5);
        QCOMPARE(ctrl.wbMode(), 0);
        QCOMPARE(ctrl.canApplyRecipeFromOriginal(), false);
        QCOMPARE(btn->property("enabled").toBool(), false);

        // Single undo restores all 5 base values.
        ctrl.undo();
        QVERIFY(std::abs(ctrl.exposureEv() - 0.75) < 1e-4);
        QCOMPARE(ctrl.wbMode(), static_cast<int>(SONY2FUJI_WB_TEMPERATURE));
        QVERIFY(std::abs(ctrl.wbTempKelvin() - 5100.0) < 0.5);
        QVERIFY(std::abs(ctrl.highlights() - (-0.30)) < 1e-4);
        QVERIFY(std::abs(ctrl.shadows() - 0.25) < 1e-4);
        QCOMPARE(ctrl.canApplyRecipeFromOriginal(), true);
    }

    // Rules 5 & 10: Raster JPG/PNG supports WB adjustment with v6 recipe; single & batch exports match.
    void testRasterWbAndSingleBatchExports() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString photoDir = tmp.filePath(QStringLiteral("photos"));
        QDir().mkpath(photoDir);
        const QString jpgA = QDir(photoDir).filePath(QStringLiteral("a.jpg"));
        QVERIFY(makeColorChart(160, 120).save(jpgA, "JPEG", 95));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(160);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.openFile(jpgA);
        QVERIFY(waitSettled(ctrl));

        ctrl.applyMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(ctrl.rasterRecipeWbLocked(), false);
        const QImage neutralWbPreview = ctrl.latestFrame()->resolveCpuImage();

        // Adjust relative WB on raster with v6 recipe.
        ctrl.setWbTempKelvin(4400.0, false);
        ctrl.setWbTint(24.0, false);
        QVERIFY(waitSettled(ctrl));
        const QImage shiftedWbPreview = ctrl.latestFrame()->resolveCpuImage();
        QVERIFY(imageMeanAbsDiff(neutralWbPreview, shiftedWbPreview) > 3.0);

        const QJsonObject wire = parseJson(rawlab::buildSessionEditStateJson(
            ctrl.darkroomState(), ctrl.catalog(), true, jpgA, nullptr));
        const QJsonObject wb = wire.value(QStringLiteral("edits")).toObject().value(QStringLiteral("white_balance")).toObject();
        QCOMPARE(wb.value(QStringLiteral("mode")).toString(), QStringLiteral("relative"));
        QVERIFY(std::abs(wb.value(QStringLiteral("relative_temperature")).toDouble() - 4400.0) < 0.5);
        QVERIFY(std::abs(wb.value(QStringLiteral("relative_tint")).toDouble() - 24.0) < 0.1);
        QCOMPARE(wire.value(QStringLiteral("edits")).toObject()
                     .value(QStringLiteral("master_recipe")).toObject()
                     .value(QStringLiteral("stacks_base")).toBool(), true);

        // Single export matches shifted WB (not zeroed).
        const QString singleOut = tmp.filePath(QStringLiteral("single.jpg"));
        QSignalSpy expSpy(&ctrl, &rawlab::DevelopController::exportFinished);
        ctrl.startExport(singleOut, 0, 0, 95, 0, 0, 0, false, false);
        QVERIFY(expSpy.wait(15000));
        QCOMPARE(expSpy.at(0).at(0).toBool(), true);
        const QImage singleImg(singleOut);
        QVERIFY(!singleImg.isNull());
        QVERIFY(imageMeanAbsDiff(neutralWbPreview, singleImg) > 3.0);
        QVERIFY(imageMeanAbsDiff(shiftedWbPreview, singleImg) < 4.0);

        // Batch export matches single export.
        const QString batchDir = tmp.filePath(QStringLiteral("batch"));
        QVERIFY(ctrl.workflow()->startBatchExport(batchDir, QString(), 0, 0, 0, 95, 0, 0, 0, false, false));
        QVERIFY(ctrl.workflow()->waitForBatchExportFinished(15000));
        const QImage batchImg(QDir(batchDir).filePath(QStringLiteral("a.jpg")));
        QVERIFY(!batchImg.isNull());
        QVERIFY(imageMeanAbsDiff(singleImg, batchImg) < 1.0);
    }

    // Rule 7: Library thumbnail rendering reflects 5 base adjustments under the same v6 recipe.
    void testRecipeThumbnailReflectsBaseAdjustments() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString photoPath = tmp.filePath(QStringLiteral("thumb_recipe.png"));
        QVERIFY(makeColorChart(160, 120).save(photoPath, "PNG"));

        rawlab::CatalogRepository catalog;
        const rawlab::MasterRecipeInfo* hamada = catalog.findMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QVERIFY(hamada != nullptr);

        auto renderThumb = [&](float baseEv) -> QImage {
            rawlab::DarkroomState st{};
            st.params.rasterInput = true;
            st.params.exposureEv = baseEv;
            rawlab::applyMasterRecipeToState(st, *hamada, true, std::nullopt);
            const std::string json = rawlab::buildCanonicalEditStateJson(st, catalog, true, photoPath, nullptr);
            sony2fuji_session* session = nullptr;
            if (sony2fuji_session_create(&session) != SONY2FUJI_STATUS_OK || session == nullptr) return {};
            sony2fuji_gpu_config gpu{};
            gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
            gpu.struct_size = sizeof(gpu);
            gpu.mode = SONY2FUJI_GPU_OFF;
            (void)sony2fuji_session_set_gpu_config(session, &gpu);
            sony2fuji_buffer rasterBuf{};
            const QByteArray pUtf8 = photoPath.toUtf8();
            if (sony2fuji_load_display_sdr_base(pUtf8.constData(), 0u, &rasterBuf, nullptr, nullptr, nullptr) != SONY2FUJI_STATUS_OK) {
                (void)sony2fuji_session_destroy(session);
                return {};
            }
            const sony2fuji_status applySt = sony2fuji_apply_params_json(session, json.c_str());
            sony2fuji_render_options_v1 opts{};
            opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
            opts.struct_size = sizeof(opts);
            opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
            opts.input_pixel_format = rasterBuf.pixel_format;
            opts.input_pixels = rasterBuf.data;
            opts.input_width = rasterBuf.width;
            opts.input_height = rasterBuf.height;
            opts.input_color_space = SONY2FUJI_COLOR_SRGB;
            opts.intent = SONY2FUJI_INTENT_PREVIEW;
            opts.output_target = SONY2FUJI_TARGET_BUFFER;
            opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
            opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
            opts.long_edge = 128u;
            opts.preview_long_edge = 128u;
            sony2fuji_buffer outBuf{};
            QImage out;
            if (applySt == SONY2FUJI_STATUS_OK &&
                sony2fuji_session_render_committed(session, &opts, &outBuf, nullptr) == SONY2FUJI_STATUS_OK &&
                outBuf.data != nullptr) {
                out = QImage(static_cast<const uchar*>(outBuf.data), int(outBuf.width), int(outBuf.height),
                             qsizetype(outBuf.stride_bytes), QImage::Format_RGBA8888).copy();
            }
            sony2fuji_release_buffer(&outBuf);
            sony2fuji_release_buffer(&rasterBuf);
            (void)sony2fuji_session_destroy(session);
            return out;
        };

        const QImage thumbNeutralBase = renderThumb(0.0f);
        const QImage thumbBrightBase = renderThumb(1.1f);
        QVERIFY(!thumbNeutralBase.isNull());
        QVERIFY(!thumbBrightBase.isNull());
        QVERIFY(imageMeanAbsDiff(thumbNeutralBase, thumbBrightBase) > 10.0);
    }

    // Rule 6: Legacy records (no overlay or mismatched id) keep exact behavior; switching to v6 resets
    // exposure/highlights/shadows/tint to 0 while keeping RAW custom temperature in 1 undo step.
    void testLegacyRecordUnchangedAndCleanSwitchToV6() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dataDir = tmp.filePath(QStringLiteral("data"));
        const QString dng = fixturePath(QStringLiteral("bayer-demosaic.dng"));

        rawlab::CatalogRepository catalog;
        rawlab::EditStoreBridge store;
        store.setDataDir(dataDir);

        rawlab::DarkroomState legacy{};
        legacy.lookKind = QStringLiteral("recipe");
        legacy.lookId = QStringLiteral("hamada_daylight_v2");
        legacy.masterRecipeSettingsVersion = 5;
        legacy.params.exposureEv = 0.18f;
        legacy.params.highlights = -0.35f;
        legacy.params.shadows = 0.12f;
        legacy.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        legacy.params.wbTempKelvin = 5200.0f;
        legacy.params.wbTint = 6.0f;
        QVERIFY(store.savePhotoEdit(dng, legacy, false));

        // Inject a stale/mismatched recipeOverlay into a parsed record -> must be dropped and treated as legacy.
        QJsonObject mismatchedRecord;
        mismatchedRecord.insert(QStringLiteral("state"), QJsonObject{
            {QStringLiteral("masterRecipeID"), QStringLiteral("hamada_daylight_v2")},
            {QStringLiteral("settings"), QJsonObject{
                {QStringLiteral("masterRecipeSettingsVersion"), 6},
                {QStringLiteral("recipeOverlay"), QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("other_recipe")},
                    {QStringLiteral("exposure"), 0.5}, {QStringLiteral("highlights"), 0.2},
                    {QStringLiteral("shadows"), 0.1}, {QStringLiteral("tint"), 2.0}
                }},
                {QStringLiteral("exposure"), 0.18}
            }}
        });
        rawlab::DarkroomState parsedMismatch{};
        rawlab::EditStoreBridge::parseRecordJsonIntoState(mismatchedRecord, catalog, parsedMismatch);
        QVERIFY(!parsedMismatch.hasActiveRecipeOverlay());

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir);
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(200);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.openFile(dng);
        QVERIFY(waitSettled(ctrl));

        QCOMPARE(ctrl.lookKind(), QStringLiteral("recipe"));
        QCOMPARE(ctrl.lookId(), QStringLiteral("hamada_daylight_v2"));
        QCOMPARE(ctrl.darkroomState().masterRecipeSettingsVersion, 5);
        QVERIFY(!ctrl.darkroomState().hasActiveRecipeOverlay());
        QVERIFY(std::abs(ctrl.exposureEv() - 0.18) < 1e-4);
        QVERIFY(std::abs(ctrl.wbTempKelvin() - 5200.0) < 0.5);
        QVERIFY(std::abs(ctrl.wbTint() - 6.0) < 1e-3);

        // Legacy wire JSON must NOT set stacks_base=true.
        const QJsonObject legacyWire = parseJson(rawlab::buildSessionEditStateJson(
            ctrl.darkroomState(), ctrl.catalog(), false, dng, nullptr));
        QCOMPARE(legacyWire.value(QStringLiteral("edits")).toObject()
                     .value(QStringLiteral("master_recipe")).toObject()
                     .value(QStringLiteral("stacks_base")).toBool(false), false);

        // Switching legacy -> new v6 recipe resets exp/hl/sh/tint to 0, keeps custom RAW temp 5200K, 1 undo step.
        const int undoBefore = ctrl.undoCount();
        ctrl.applyMasterRecipe(QStringLiteral("takashi_yasui_zen"));
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(ctrl.undoCount(), undoBefore + 1);
        QCOMPARE(ctrl.lookId(), QStringLiteral("takashi_yasui_zen"));
        QCOMPARE(ctrl.darkroomState().masterRecipeSettingsVersion, 6);
        QVERIFY(ctrl.darkroomState().hasActiveRecipeOverlay());
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-5);
        QVERIFY(std::abs(ctrl.highlights()) < 1e-5);
        QVERIFY(std::abs(ctrl.shadows()) < 1e-5);
        QCOMPARE(ctrl.wbMode(), static_cast<int>(SONY2FUJI_WB_TEMPERATURE));
        QVERIFY(std::abs(ctrl.wbTempKelvin() - 5200.0) < 0.5);
        QVERIFY(std::abs(ctrl.wbTint()) < 1e-4);

        ctrl.undo();
        QCOMPARE(ctrl.lookId(), QStringLiteral("hamada_daylight_v2"));
        QVERIFY(!ctrl.darkroomState().hasActiveRecipeOverlay());
        QVERIFY(std::abs(ctrl.exposureEv() - 0.18) < 1e-4);
        QVERIFY(std::abs(ctrl.wbTint() - 6.0) < 1e-3);
    }

    // Rule 8: Looks-only Copy/Paste & Presets preserve target's 5 base values & include recipe_overlay in recipe_context.
    void testLooksOnlyTransferAndPresetKeepTargetBase() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        rawlab::CatalogRepository catalog;

        rawlab::DarkroomState src{};
        src.params.exposureEv = 0.90f;
        src.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        src.params.wbTempKelvin = 5000.0f;
        src.params.wbTint = 15.0f;
        src.params.highlights = -0.35f;
        src.params.shadows = 0.25f;
        const rawlab::MasterRecipeInfo* hamada = catalog.findMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QVERIFY(hamada != nullptr);
        rawlab::applyMasterRecipeToState(src, *hamada, false, std::nullopt);
        src.params.lookStrength = 0.80f;

        rawlab::TransferModuleScope looksOnly{};
        looksOnly.looks = true;
        looksOnly.light = false;
        looksOnly.curve = false;
        looksOnly.wb = false;
        looksOnly.color = false;
        looksOnly.detail = false;
        looksOnly.effects = false;

        QJsonObject payload;
        QString err;
        QVERIFY2(rawlab::AdjustmentTransferBridge::captureTransferPayload(
            src, catalog, false, QStringLiteral("/tmp/src.dng"), looksOnly, payload, &err), qPrintable(err));
        const QJsonObject rc = payload.value(QStringLiteral("source")).toObject().value(QStringLiteral("recipe")).toObject();
        QCOMPARE(rc.value(QStringLiteral("settings_version")).toInt(), 6);
        QCOMPARE(rc.value(QStringLiteral("recipe_overlay")).toObject().value(QStringLiteral("id")).toString(),
                 QStringLiteral("hamada_daylight_v2"));
        QVERIFY(!payload.value(QStringLiteral("values")).toObject().contains(QStringLiteral("light.exposure")));

        // Save as user preset and reload via PresetStoreBridge.
        rawlab::PresetStoreBridge presetStore;
        presetStore.setDataDir(tmp.filePath(QStringLiteral("data")));
        rawlab::UserPresetEntry saved;
        QVERIFY2(presetStore.savePreset(QStringLiteral("Hamada Looks Only"), payload, true, &saved, nullptr, &err), qPrintable(err));
        QVector<rawlab::UserPresetEntry> listed;
        QVERIFY(presetStore.listPresets(listed, &err));
        QCOMPARE(listed.size(), 1);

        // Apply to target photo with its own 5 base adjustments -> target keeps all 5 base values + full v6 recipe.
        rawlab::DarkroomState target{};
        target.params.exposureEv = -0.45f;
        target.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        target.params.wbTempKelvin = 7200.0f;
        target.params.wbTint = -9.0f;
        target.params.highlights = 0.22f;
        target.params.shadows = 0.33f;

        rawlab::DarkroomState out{};
        bool changed = false;
        QVERIFY2(rawlab::AdjustmentTransferBridge::prepareAndApplyTransfer(
            listed.front().payload, target, catalog, false, false, QStringLiteral("/tmp/dst.dng"),
            std::make_pair(5500.0, 0.0), out, changed, &err), qPrintable(err));
        QVERIFY(changed);
        QCOMPARE(out.lookKind, QStringLiteral("recipe"));
        QCOMPARE(out.lookId, QStringLiteral("hamada_daylight_v2"));
        QCOMPARE(out.masterRecipeSettingsVersion, 6);
        QVERIFY(out.hasActiveRecipeOverlay());
        QVERIFY(std::abs(out.params.lookStrength - 0.80f) < 1e-4f);
        QVERIFY(std::abs(out.params.exposureEv - (-0.45f)) < 1e-4f);
        QVERIFY(std::abs(out.params.wbTempKelvin - 7200.0f) < 0.5f);
        QVERIFY(std::abs(out.params.wbTint - (-9.0f)) < 1e-3f);
        QVERIFY(std::abs(out.params.highlights - 0.22f) < 1e-4f);
        QVERIFY(std::abs(out.params.shadows - 0.33f) < 1e-4f);

        // Task 66 check #1: Full copy of RAW (v6 recipe, Camera WB) -> JPG raster -> re-copy -> validate -> save preset.
        rawlab::DarkroomState rawCam{};
        rawCam.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_CAMERA);
        rawlab::applyMasterRecipeToState(rawCam, *hamada, false, std::make_pair(5500.0, 2.0));
        QJsonObject fullRawPayload;
        QVERIFY2(rawlab::AdjustmentTransferBridge::captureTransferPayload(
            rawCam, catalog, false, QStringLiteral("/tmp/raw_cam.dng"),
            rawlab::TransferModuleScope::copyDefault(), fullRawPayload, &err), qPrintable(err));
        rawlab::DarkroomState jpgTarget{};
        jpgTarget.params.rasterInput = true;
        rawlab::DarkroomState jpgOut{};
        QVERIFY2(rawlab::AdjustmentTransferBridge::prepareAndApplyTransfer(
            fullRawPayload, jpgTarget, catalog, true, false, QStringLiteral("/tmp/dst.jpg"),
            std::nullopt, jpgOut, changed, &err), qPrintable(err));
        QCOMPARE(jpgOut.lookKind, QStringLiteral("recipe"));
        QVERIFY(jpgOut.hasActiveRecipeOverlay());
        QJsonObject recopyPayload;
        QVERIFY2(rawlab::AdjustmentTransferBridge::captureTransferPayload(
            jpgOut, catalog, true, QStringLiteral("/tmp/dst.jpg"),
            rawlab::TransferModuleScope::copyDefault(), recopyPayload, &err), qPrintable(err));
        const QJsonObject recopyVals = recopyPayload.value(QStringLiteral("values")).toObject();
        QCOMPARE(recopyVals.value(QStringLiteral("color.white_balance.mode")).toString(), QStringLiteral("none"));
        QVERIFY(recopyVals.value(QStringLiteral("color.white_balance.tint")).isNull());
        QVERIFY2(rawlab::AdjustmentTransferBridge::validateTransferPayload(recopyPayload, nullptr, &err), qPrintable(err));
        QVERIFY2(presetStore.savePreset(QStringLiteral("RawToJpg V6 Preset"), recopyPayload, true, &saved, nullptr, &err), qPrintable(err));
    }

    // Rule 9: Photo assistant preserves base, writes recipeOverlay, exposes read-only recipe_overlay, allows JPG WB.
    void testAgentRecipeOverlayAndRasterWb() {
        rawlab::CatalogRepository catalog;
        rawlab::DarkroomState st{};
        st.params.rasterInput = true;
        st.params.exposureEv = 0.55f;
        st.params.highlights = -0.20f;
        st.params.shadows = 0.15f;
        st.params.wbTempKelvin = 5600.0f;
        st.params.wbTint = -7.0f;

        const QJsonObject changes{
            {QStringLiteral("looks.reference"), QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("recipe")},
                {QStringLiteral("id"), QStringLiteral("hamada_daylight_v2")}
            }},
            {QStringLiteral("color.white_balance.temperature_kelvin"), 4800.0}
        };
        const rawlab::AgentApplyResult res = rawlab::AgentParameterMapper::applyChanges(
            changes, st, catalog, QStringLiteral("absolute"), QStringLiteral("ui"),
            true, true, std::nullopt, QStringLiteral("win-1"), nullptr);
        QVERIFY(res.appliedFields.contains(QStringLiteral("looks.reference")));
        QVERIFY(res.appliedFields.contains(QStringLiteral("color.white_balance.temperature_kelvin")));
        QVERIFY(!res.clampedFields.contains(QStringLiteral("color.white_balance.temperature_kelvin")));
        QCOMPARE(st.lookKind, QStringLiteral("recipe"));
        QCOMPARE(st.masterRecipeSettingsVersion, 6);
        QVERIFY(st.hasActiveRecipeOverlay());
        QVERIFY(std::abs(st.params.exposureEv - 0.55f) < 1e-4f);
        QVERIFY(std::abs(st.params.highlights - (-0.20f)) < 1e-4f);
        QVERIFY(std::abs(st.params.shadows - 0.15f) < 1e-4f);
        QVERIFY(std::abs(st.params.wbTempKelvin - 4800.0f) < 0.5f);

        const QJsonObject snap = rawlab::AgentParameterMapper::snapshotStatePayload(
            st, QStringLiteral("/tmp/a.jpg"), QStringLiteral("win-1"), false, false, QString());
        QVERIFY(snap.value(QStringLiteral("recipe_overlay")).isObject());
        QCOMPARE(snap.value(QStringLiteral("recipe_overlay")).toObject().value(QStringLiteral("id")).toString(),
                 QStringLiteral("hamada_daylight_v2"));
    }

    // Rule 11: opticalDiffusion & filmEmulsion are applied from v6 recipe and scaled strictly per 56-report.md.
    void testAnalogFieldsAppliedAndScaledByStrength() {
        rawlab::CatalogRepository catalog;
        const rawlab::MasterRecipeInfo* iwona = catalog.findMasterRecipe(QStringLiteral("iwona_fairy_tale"));
        QVERIFY(iwona != nullptr);

        rawlab::DarkroomState st{};
        rawlab::applyMasterRecipeToState(st, *iwona, false, std::nullopt);
        QVERIFY(st.opticalDiffusion.enabled);
        QVERIFY(st.filmEmulsion.enabled);
        const double origDiffIntensity = st.opticalDiffusion.intensity;
        const double origFilmStrength = st.filmEmulsion.strength;
        const double origFilmExp = st.filmEmulsion.exposureEv;
        QVERIFY(origDiffIntensity > 0.1);
        QVERIFY(origFilmStrength > 0.1);

        // s = 0.5: only diffusion.intensity and film.strength scale; film.exposure_ev does NOT scale.
        st.params.lookStrength = 0.5f;
        const QJsonObject j50 = parseJson(rawlab::buildSessionEditStateJson(st, catalog, false, QStringLiteral("/tmp/a.dng")));
        const QJsonObject e50 = j50.value(QStringLiteral("edits")).toObject();
        QCOMPARE(e50.value(QStringLiteral("optical_diffusion")).toObject().value(QStringLiteral("enabled")).toBool(), true);
        QVERIFY(std::abs(e50.value(QStringLiteral("optical_diffusion")).toObject().value(QStringLiteral("intensity")).toDouble() - origDiffIntensity * 0.5) < 1e-4);
        QCOMPARE(e50.value(QStringLiteral("film_emulsion")).toObject().value(QStringLiteral("enabled")).toBool(), true);
        QVERIFY(std::abs(e50.value(QStringLiteral("film_emulsion")).toObject().value(QStringLiteral("strength")).toDouble() - origFilmStrength * 0.5) < 1e-4);
        QVERIFY(std::abs(e50.value(QStringLiteral("film_emulsion")).toObject().value(QStringLiteral("exposure_ev")).toDouble() - origFilmExp) < 1e-4);

        // s = 2.0: clamped to [0,3] for diffusion.intensity and [0,1] for film.strength.
        st.params.lookStrength = 2.0f;
        const QJsonObject j200 = parseJson(rawlab::buildSessionEditStateJson(st, catalog, false, QStringLiteral("/tmp/a.dng")));
        const QJsonObject e200 = j200.value(QStringLiteral("edits")).toObject();
        QVERIFY(std::abs(e200.value(QStringLiteral("optical_diffusion")).toObject().value(QStringLiteral("intensity")).toDouble() - std::min(3.0, origDiffIntensity * 2.0)) < 1e-4);
        QVERIFY(std::abs(e200.value(QStringLiteral("film_emulsion")).toObject().value(QStringLiteral("strength")).toDouble() - std::min(1.0, origFilmStrength * 2.0)) < 1e-4);

        // s = 0.0: enabled=false.
        st.params.lookStrength = 0.0f;
        const QJsonObject j0 = parseJson(rawlab::buildSessionEditStateJson(st, catalog, false, QStringLiteral("/tmp/a.dng")));
        const QJsonObject e0 = j0.value(QStringLiteral("edits")).toObject();
        QCOMPARE(e0.value(QStringLiteral("optical_diffusion")).toObject().value(QStringLiteral("enabled")).toBool(), false);
        QCOMPARE(e0.value(QStringLiteral("film_emulsion")).toObject().value(QStringLiteral("enabled")).toBool(), false);

        // Switching to a recipe without analog clears both.
        const rawlab::MasterRecipeInfo* hamada = catalog.findMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QVERIFY(hamada != nullptr);
        rawlab::applyMasterRecipeToState(st, *hamada, false, std::nullopt);
        QVERIFY(st.opticalDiffusion.isDefault());
        QVERIFY(st.filmEmulsion.isDefault());
    }

    // Task 65: Retired CineStill 800T recipe handling (active once shared retirement commit is merged).
    void testRetiredCinestill800tBehavior() {
        rawlab::CatalogRepository catalog;
        const rawlab::MasterRecipeInfo* cs = catalog.findMasterRecipe(QStringLiteral("cinestill_800t"));
        QVERIFY(cs != nullptr);
        QCOMPARE(catalog.masterRecipes().size(), size_t(14));
        if (!cs->retired) {
            QSKIP("Waiting for shared Task 65 retirement commit on feature/master-recipes-v6");
        }

        // 1) Selectable list has 13 and excludes cinestill_800t.
        const QVariantList selectable = catalog.masterRecipesVariant();
        QCOMPARE(selectable.size(), 13);
        for (const QVariant& item : selectable) {
            QVERIFY(item.toMap().value(QStringLiteral("id")).toString() != QStringLiteral("cinestill_800t"));
        }

        // 2) Newly applying cinestill_800t via controller or agent is rejected.
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString dng = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        rawlab::DevelopController ctrl;
        ctrl.setDataDir(tmp.filePath(QStringLiteral("data")));
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(160);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.openFile(dng);
        QVERIFY(waitSettled(ctrl));

        ctrl.applyMasterRecipe(QStringLiteral("cinestill_800t"));
        QCOMPARE(ctrl.lookKind(), QStringLiteral("neutral"));
        QVERIFY(!ctrl.errorMessage().isEmpty());

        rawlab::DarkroomState agentSt{};
        bool threw = false;
        try {
            (void)rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{{QStringLiteral("looks.reference"), QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("recipe")},
                    {QStringLiteral("id"), QStringLiteral("cinestill_800t")}
                }}},
                agentSt, catalog, QStringLiteral("diff"), QStringLiteral("ui"),
                true, false, std::nullopt, QStringLiteral("win-ret"), nullptr);
        } catch (const rawlab::AgentRpcException& ex) {
            threw = (ex.code() == rawlab::AgentRpcErrorCode::InvalidParams);
        }
        QVERIFY(threw);

        // 3) Legacy photo with cinestill_800t opens with name, disables "Apply from Original",
        // renders unchanged, and allows copy + reset.
        rawlab::EditStoreBridge store;
        store.setDataDir(ctrl.dataDir());
        rawlab::DarkroomState legacyCs{};
        legacyCs.lookKind = QStringLiteral("recipe");
        legacyCs.lookId = QStringLiteral("cinestill_800t");
        legacyCs.masterRecipeSettingsVersion = 5;
        legacyCs.params.exposureEv = 0.15f;
        QVERIFY(store.savePhotoEdit(dng, legacyCs, false));

        ctrl.openFile(dng);
        QVERIFY(waitSettled(ctrl));
        QCOMPARE(ctrl.lookKind(), QStringLiteral("recipe"));
        QCOMPARE(ctrl.lookId(), QStringLiteral("cinestill_800t"));
        QVERIFY(!ctrl.activeLookTitle().isEmpty());
        QCOMPARE(ctrl.canApplyRecipeFromOriginal(), false);

        QJsonObject legacyCopy;
        QString err;
        QVERIFY2(rawlab::AdjustmentTransferBridge::captureTransferPayload(
            ctrl.darkroomState(), ctrl.catalog(), false, dng,
            rawlab::TransferModuleScope::copyDefault(), legacyCopy, &err), qPrintable(err));
        ctrl.setNeutralLook();
        QCOMPARE(ctrl.lookKind(), QStringLiteral("neutral"));
    }

    // Task 72: Unified raster relative WB persistence, legacy Linux JPG readback, and agent mode alignment.
    void testRasterRelativeWbPersistenceInteropAndAgentMode() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QString jpgPath = tmp.filePath(QStringLiteral("sample.jpg"));
        const QString plainJpgPath = tmp.filePath(QStringLiteral("plain.jpg"));
        const QString dngPath = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(makeColorChart(96, 72).save(jpgPath, "JPEG", 95));
        QVERIFY(makeColorChart(96, 72).save(plainJpgPath, "JPEG", 95));

        QFile fxFile(QDir(QStringLiteral(RAWLAB_SOURCE_ROOT)).filePath(QStringLiteral("lutools/tests/store/raster-relative-wb-v6-interop.json")));
        QVERIFY(fxFile.open(QIODevice::ReadOnly));
        const QJsonObject fixture = QJsonDocument::fromJson(fxFile.readAll()).object();
        const double expTemp = fixture.value(QStringLiteral("expected")).toObject().value(QStringLiteral("temperature")).toDouble();
        const double expTint = fixture.value(QStringLiteral("expected")).toObject().value(QStringLiteral("tint")).toDouble();

        rawlab::CatalogRepository catalog;
        const rawlab::MasterRecipeInfo* hamada = catalog.findMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QVERIFY(hamada != nullptr);

        // 1. Linux save writes "拍摄时设置" + temp/tint for JPG (with v6 recipe and plain JPG), while RAW writes "自定义"
        rawlab::EditStoreBridge store;
        store.setDataDir(tmp.filePath(QStringLiteral("data")));
        rawlab::DarkroomState jpgState{};
        jpgState.params.rasterInput = true;
        jpgState.params.exposureEv = 0.25f;
        jpgState.params.wbTempKelvin = static_cast<float>(expTemp);
        jpgState.params.wbTint = static_cast<float>(expTint);
        rawlab::applyMasterRecipeToState(jpgState, *hamada, true, std::nullopt);
        QVERIFY(store.savePhotoEdit(jpgPath, jpgState, true));

        rawlab::DarkroomState plainState{};
        plainState.params.rasterInput = true;
        plainState.params.wbTempKelvin = static_cast<float>(expTemp);
        plainState.params.wbTint = static_cast<float>(expTint);
        QVERIFY(store.savePhotoEdit(plainJpgPath, plainState, true));

        rawlab::DarkroomState rawState{};
        rawState.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        rawState.params.wbTempKelvin = 5400.0f;
        rawState.params.wbTint = 8.0f;
        QVERIFY(store.savePhotoEdit(dngPath, rawState, false));

        const auto savedSettingsFor = [&](const QString& p) {
            sony2fuji_store* nativeStore = nullptr;
            const sony2fuji_status openSt = sony2fuji_store_open(
                store.dataDir().toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &nativeStore);
            if (openSt != SONY2FUJI_STATUS_OK || nativeStore == nullptr) {
                return QJsonObject{};
            }
            int32_t found = 0;
            sony2fuji_blob blob{};
            const QString canon = QFileInfo(p).canonicalFilePath();
            QJsonObject settings;
            if (sony2fuji_edits_get(nativeStore, canon.toUtf8().constData(), 0, &found, &blob) == SONY2FUJI_STATUS_OK && found != 0 && blob.data != nullptr) {
                const QJsonObject rec = QJsonDocument::fromJson(
                    QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
                ).object();
                settings = rec.value(QStringLiteral("state")).toObject().value(QStringLiteral("settings")).toObject();
            }
            sony2fuji_release_blob(&blob);
            sony2fuji_store_close(nativeStore);
            return settings;
        };
        const QJsonObject jpgSaved = savedSettingsFor(jpgPath);
        QCOMPARE(jpgSaved.value(QStringLiteral("whiteBalanceMode")).toString(), QStringLiteral("camera"));
        QVERIFY(std::abs(jpgSaved.value(QStringLiteral("temperature")).toDouble() - expTemp) < 1e-4);
        QVERIFY(std::abs(jpgSaved.value(QStringLiteral("tint")).toDouble() - expTint) < 1e-4);
        QCOMPARE(savedSettingsFor(plainJpgPath).value(QStringLiteral("whiteBalanceMode")).toString(), QStringLiteral("camera"));
        QCOMPARE(savedSettingsFor(dngPath).value(QStringLiteral("whiteBalanceMode")).toString(), QStringLiteral("custom"));

        // 2. Reading unified ("拍摄时设置"), canonical ("camera"), and legacy Linux ("自定义") records preserves 4400K/+24 identically
        const QList<QJsonObject> recordsToParse = {
            fixture.value(QStringLiteral("mac_mcp_and_linux_record")).toObject(),
            QJsonObject{{QStringLiteral("state"), fixture.value(QStringLiteral("canonical_record")).toObject()}},
            fixture.value(QStringLiteral("legacy_linux_custom_wb_record")).toObject(),
        };
        for (const QJsonObject& rec : recordsToParse) {
            rawlab::DarkroomState parsed{};
            rawlab::EditStoreBridge::parseRecordJsonIntoState(rec, catalog, parsed);
            parsed.params.rasterInput = true;
            QVERIFY(std::abs(parsed.params.wbTempKelvin - expTemp) < 1e-3);
            QVERIFY(std::abs(parsed.params.wbTint - expTint) < 1e-3);

            const QJsonObject wire = parseJson(rawlab::buildSessionEditStateJson(parsed, catalog, true, jpgPath, nullptr));
            const QJsonObject wb = wire.value(QStringLiteral("edits")).toObject().value(QStringLiteral("white_balance")).toObject();
            QCOMPARE(wb.value(QStringLiteral("mode")).toString(), QStringLiteral("relative"));
            QVERIFY(std::abs(wb.value(QStringLiteral("relative_temperature")).toDouble() - expTemp) < 1e-3);
            QVERIFY(std::abs(wb.value(QStringLiteral("relative_tint")).toDouble() - expTint) < 1e-3);

            // Agent snapshot reports "relative" for non-default raster temp/tint even when wbMode==0
            const QJsonObject snap = rawlab::AgentParameterMapper::snapshotStatePayload(
                parsed, jpgPath, QStringLiteral("win-wb"), false, false, QString());
            const QJsonObject ui = snap.value(QStringLiteral("state_ui")).toObject();
            QCOMPARE(ui.value(QStringLiteral("color.white_balance.mode")).toString(), QStringLiteral("relative"));
            QVERIFY(std::abs(ui.value(QStringLiteral("color.white_balance.temperature_kelvin")).toDouble() - expTemp) < 1e-3);
            QVERIFY(std::abs(ui.value(QStringLiteral("color.white_balance.tint")).toDouble() - expTint) < 1e-3);
        }
    }

    // Task 92: Agent replace clears active v6 recipe diffusion/emulsion while keeping user analog when no recipe is active.
    void testAgentReplaceClearsActiveV6RecipeEffectsAndKeepsUserAnalog() {
        rawlab::CatalogRepository catalog;
        const rawlab::BundledLookInfo* availLook = nullptr;
        for (const auto& look : catalog.bundledLooks()) {
            if (look.available) {
                availLook = &look;
                break;
            }
        }
        QVERIFY(availLook != nullptr);

        for (const QString& recipeId : {QStringLiteral("iwona_fairy_tale"), QStringLiteral("billy_dinh_cinema")}) {
            const rawlab::MasterRecipeInfo* recipe = catalog.findMasterRecipe(recipeId);
            QVERIFY(recipe != nullptr);

            // Replace -> neutral clears recipe opticalDiffusion & filmEmulsion.
            rawlab::DarkroomState stNeutral{};
            rawlab::applyMasterRecipeToState(stNeutral, *recipe, false, std::nullopt);
            QVERIFY(stNeutral.hasActiveRecipeOverlay());
            QVERIFY(stNeutral.opticalDiffusion.enabled);
            if (recipeId == QStringLiteral("iwona_fairy_tale")) {
                QVERIFY(stNeutral.filmEmulsion.enabled);
            }
            const rawlab::AgentApplyResult neutralRes = rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{
                    {QStringLiteral("looks.reference"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("neutral")}}},
                    {QStringLiteral("light.exposure"), 0.25}
                },
                stNeutral, catalog, QStringLiteral("replace"), QStringLiteral("ui"),
                false, false, std::nullopt, QStringLiteral("win-rep-n"), nullptr);
            QVERIFY(neutralRes.clampedFields.isEmpty());
            QCOMPARE(stNeutral.lookKind, QStringLiteral("neutral"));
            QVERIFY(stNeutral.lookId.isEmpty());
            QVERIFY(!stNeutral.hasActiveRecipeOverlay());
            QVERIFY(!stNeutral.opticalDiffusion.enabled);
            QVERIFY(!stNeutral.filmEmulsion.enabled);
            QVERIFY(std::abs(stNeutral.params.exposureEv - 0.25f) < 1e-4f);

            // Replace -> bundled film look clears recipe opticalDiffusion & filmEmulsion and activates film look.
            rawlab::DarkroomState stFilm{};
            rawlab::applyMasterRecipeToState(stFilm, *recipe, false, std::nullopt);
            const rawlab::AgentApplyResult filmRes = rawlab::AgentParameterMapper::applyChanges(
                QJsonObject{
                    {QStringLiteral("looks.reference"), QJsonObject{
                        {QStringLiteral("kind"), QStringLiteral("builtin")},
                        {QStringLiteral("id"), availLook->id}
                    }}
                },
                stFilm, catalog, QStringLiteral("replace"), QStringLiteral("ui"),
                false, false, std::nullopt, QStringLiteral("win-rep-f"), nullptr);
            QVERIFY(filmRes.clampedFields.isEmpty());
            QCOMPARE(stFilm.lookKind, QStringLiteral("builtin"));
            QCOMPARE(stFilm.lookId, availLook->id);
            QCOMPARE(stFilm.params.lookPath, availLook->lutPath.toStdString());
            QVERIFY(!stFilm.hasActiveRecipeOverlay());
            QVERIFY(!stFilm.opticalDiffusion.enabled);
            QVERIFY(!stFilm.filmEmulsion.enabled);
        }

        // Without an active v6 recipe, user-configured diffusion & film emulsion stay intact across replace.
        rawlab::DarkroomState userSt{};
        userSt.opticalDiffusion.enabled = true;
        userSt.opticalDiffusion.intensity = 0.65;
        userSt.filmEmulsion.enabled = true;
        userSt.filmEmulsion.stock = QStringLiteral("Portra 400");
        userSt.filmEmulsion.strength = 0.72;
        const rawlab::AgentApplyResult userRes = rawlab::AgentParameterMapper::applyChanges(
            QJsonObject{{QStringLiteral("light.exposure"), 0.3}},
            userSt, catalog, QStringLiteral("replace"), QStringLiteral("ui"),
            false, false, std::nullopt, QStringLiteral("win-rep-u"), nullptr);
        QVERIFY(userRes.clampedFields.isEmpty());
        QVERIFY(std::abs(userSt.params.exposureEv - 0.3f) < 1e-4f);
        QVERIFY(userSt.opticalDiffusion.enabled);
        QVERIFY(std::abs(userSt.opticalDiffusion.intensity - 0.65) < 1e-6);
        QVERIFY(userSt.filmEmulsion.enabled);
        QCOMPARE(userSt.filmEmulsion.stock, QStringLiteral("Portra 400"));
        QVERIFY(std::abs(userSt.filmEmulsion.strength - 0.72) < 1e-6);
    }
};

QTEST_MAIN(MasterRecipeV6Tests)
#include "master_recipe_v6_tests.moc"
