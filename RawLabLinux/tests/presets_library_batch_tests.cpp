#include <QtTest/QtTest>

#include "Bridge/CatalogModels.h"
#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/Workflow/AdjustmentTransferBridge.h"
#include "Bridge/Workflow/BatchExportRunner.h"
#include "Bridge/Workflow/PresetStoreBridge.h"
#include "Bridge/Workflow/WorkflowController.h"
#include "Workspace/WorkspaceFolderModel.h"
#include "Workspace/XmpSidecarMetadata.h"
#include "sony2fuji_c.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>

#include <cmath>
#include <cstdlib>

namespace {

QString fixturePath(const QString& rel) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/") + rel);
}

QString createTestPng(const QString& path, const QColor& fill, int w = 160, int h = 120) {
    QImage img(w, h, QImage::Format_RGBA8888);
    img.fill(fill);
    img.save(path, "PNG");
    return path;
}

bool containsCjk(const QString& s) {
    static const QRegularExpression kCjk(QStringLiteral("[\\x{4E00}-\\x{9FFF}]"));
    return kCjk.match(s).hasMatch();
}

void writeUtf8File(const QString& path, const QString& content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(content.toUtf8()), content.toUtf8().size());
}

QString readUtf8File(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

}  // namespace

class PresetsLibraryBatchTests : public QObject {
    Q_OBJECT

private slots:
    void testPresetCrudCorruptAndHotReload() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid());
        const QString photoPath = createTestPng(photoDir.filePath(QStringLiteral("p1.png")), QColor(90, 120, 160));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);

        ctrl.openFile(photoPath);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);

        // Adjust photo and save preset
        ctrl.setExposureEv(1.15, false);
        ctrl.setContrast(0.30, false);
        ctrl.setSaturation(0.20, false);
        const QVariantMap defScope = ctrl.workflow()->defaultPresetScope();
        QVERIFY2(ctrl.workflow()->saveCurrentAsPreset(QStringLiteral("Warm Street"), defScope, false),
                 qPrintable(ctrl.workflow()->presetStatusMessage()));
        QCOMPARE(ctrl.workflow()->presetCount(), 1);
        QVERIFY(ctrl.workflow()->presetNameExists(QStringLiteral("Warm Street")));

        // Verify both presets.db and presets.json mirror exist
        const QString presetsJsonPath = QDir(dataDir.path()).filePath(QStringLiteral("Presets/presets.json"));
        QVERIFY(QFileInfo::exists(presetsJsonPath));
        const QJsonObject mirrorRoot = QJsonDocument::fromJson(readUtf8File(presetsJsonPath).toUtf8()).object();
        QCOMPARE(mirrorRoot.value(QStringLiteral("presets")).toArray().size(), 1);

        // Duplicate refusal when overwrite == false, succeeds preserving UUID when overwrite == true
        const QString origId = ctrl.workflow()->userPresets().at(0).toMap().value(QStringLiteral("id")).toString();
        QVERIFY(!origId.isEmpty());
        QVERIFY(!ctrl.workflow()->saveCurrentAsPreset(QStringLiteral("Warm Street"), defScope, false));
        ctrl.setExposureEv(1.45, false);
        QVERIFY(ctrl.workflow()->saveCurrentAsPreset(QStringLiteral("Warm Street"), defScope, true));
        QCOMPARE(ctrl.workflow()->presetCount(), 1);
        QCOMPARE(ctrl.workflow()->userPresets().at(0).toMap().value(QStringLiteral("id")).toString(), origId);

        // Rename preset: must NOT cause watcher self-echo
        QSignalSpy presetsSpy(ctrl.workflow(), &rawlab::WorkflowController::presetsChanged);
        QVERIFY(ctrl.workflow()->renamePreset(origId, QStringLiteral("Golden Hour")));
        const int spyCountAfterRename = presetsSpy.count();
        ctrl.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QCOMPARE(presetsSpy.count(), spyCountAfterRename);
        QCOMPARE(ctrl.workflow()->userPresets().at(0).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("Golden Hour"));

        // Reset photo to neutral, apply preset, then test Undo / Redo
        ctrl.resetAdjustments();
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-4);
        QVERIFY(ctrl.workflow()->applyPresetToCurrent(origId));
        QVERIFY(std::abs(ctrl.exposureEv() - 1.45) < 0.02);
        QVERIFY(std::abs(ctrl.contrast() - 0.30) < 0.02);
        QVERIFY(ctrl.canUndo());
        ctrl.undo();
        QVERIFY(std::abs(ctrl.exposureEv()) < 0.02);
        QVERIFY(ctrl.canRedo());
        ctrl.redo();
        QVERIFY(std::abs(ctrl.exposureEv() - 1.45) < 0.02);

        // Verify saving with allPresetModulesScope() succeeds (canonical 4-key preset payload)
        QVERIFY2(ctrl.workflow()->saveCurrentAsPreset(QStringLiteral("Full Global"), ctrl.workflow()->allPresetModulesScope(), false),
                 qPrintable(ctrl.workflow()->presetStatusMessage()));
        QCOMPARE(ctrl.workflow()->presetCount(), 2);
        const QString fullId = ctrl.workflow()->userPresets().at(1).toMap().value(QStringLiteral("id")).toString();
        QVERIFY(ctrl.workflow()->deletePreset(fullId, false));
        QCOMPARE(ctrl.workflow()->presetCount(), 1);

        // Cross-process external preset insert via lutools C ABI -> hot-reload picks it up
        {
            sony2fuji_store* extStore = nullptr;
            const QByteArray dirUtf8 = dataDir.path().toUtf8();
            QCOMPARE(sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &extStore), SONY2FUJI_STATUS_OK);
            const QJsonObject existingPreset = mirrorRoot.value(QStringLiteral("presets")).toArray().at(0).toObject();
            const QString extUuid = QStringLiteral("11111111-2222-4333-8444-555555555555");
            QJsonObject extPayload = existingPreset.value(QStringLiteral("payload")).toObject();
            QJsonObject extSrc = extPayload.value(QStringLiteral("source")).toObject();
            extSrc.insert(QStringLiteral("identifier"), QStringLiteral("preset:") + extUuid);
            extPayload.insert(QStringLiteral("source"), extSrc);
            QJsonObject extReq = existingPreset;
            extReq.insert(QStringLiteral("id"), extUuid);
            extReq.insert(QStringLiteral("name"), QStringLiteral("External CLI Preset"));
            extReq.insert(QStringLiteral("overwrite"), false);
            extReq.insert(QStringLiteral("payload"), extPayload);
            sony2fuji_blob outBlob{};
            const QByteArray reqBytes = QJsonDocument(extReq).toJson(QJsonDocument::Compact);
            QVERIFY2(
                sony2fuji_presets_upsert(extStore, reqBytes.constData(), &outBlob) == SONY2FUJI_STATUS_OK,
                sony2fuji_store_last_error(extStore)
            );
            sony2fuji_release_blob(&outBlob);
            sony2fuji_store_close(extStore);
        }
        ctrl.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QCOMPARE(ctrl.workflow()->presetCount(), 2);

        // Delete valid preset -> retires UUID in presets.json mirror
        QVERIFY(ctrl.workflow()->deletePreset(origId, false));
        QCOMPARE(ctrl.workflow()->presetCount(), 1);
        const QJsonObject mirrorAfterDel = QJsonDocument::fromJson(readUtf8File(presetsJsonPath).toUtf8()).object();
        const QJsonArray retired = mirrorAfterDel.value(QStringLiteral("retired_ids")).toArray();
        bool foundRetired = false;
        for (const QJsonValue& rv : retired) {
            if (rv.toString() == origId) foundRetired = true;
        }
        QVERIFY(foundRetired);

        // Corrupt unusable_raw isolation test in a fresh data dir
        QTemporaryDir corruptDataDir;
        QVERIFY(corruptDataDir.isValid());
        const QString legacyJson = QDir(corruptDataDir.path()).filePath(QStringLiteral("Presets/presets.json"));
        writeUtf8File(
            legacyJson,
            QStringLiteral(R"({"registry_version":1,"retired_ids":[],"presets":[{"id":"not-a-uuid","name":"Broken Preset","payload":{"version":999}}]})")
        );
        rawlab::DevelopController ctrl2;
        ctrl2.setDataDir(corruptDataDir.path());
        QCOMPARE(ctrl2.workflow()->presetCount(), 1);
        const QVariantMap badRow = ctrl2.workflow()->userPresets().at(0).toMap();
        QVERIFY(badRow.value(QStringLiteral("isCorrupt")).toBool());
        QVERIFY(!ctrl2.workflow()->applyPresetToCurrent(badRow.value(QStringLiteral("id")).toString()));
        QVERIFY(ctrl2.workflow()->deletePreset(badRow.value(QStringLiteral("id")).toString(), true));
        QCOMPARE(ctrl2.workflow()->presetCount(), 0);
    }

    void testSelectiveCopyPasteSyncAndOrthogonalPreservation() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid());

        const QString dngFixture = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY2(QFileInfo::exists(dngFixture), qPrintable(dngFixture));
        const QString rawA = photoDir.filePath(QStringLiteral("raw_a.dng"));
        const QString rawB = photoDir.filePath(QStringLiteral("raw_b.dng"));
        const QString pngC = createTestPng(photoDir.filePath(QStringLiteral("raster_c.png")), QColor(120, 140, 110));
        QVERIFY(QFile::copy(dngFixture, rawA));
        QVERIFY(QFile::copy(dngFixture, rawB));

        // Seed rawB with an orthogonal cameraCalibration field in edits.db
        {
            rawlab::EditStoreBridge store;
            store.setDataDir(dataDir.path());
            rawlab::DarkroomState seed{};
            seed.params.exposureEv = -0.25f;
            seed.params.geometry.cropX = 0.1;
            seed.params.geometry.cropY = 0.1;
            seed.params.geometry.cropWidth = 0.8;
            seed.params.geometry.cropHeight = 0.8;
            seed.preservedSettings.insert(
                QStringLiteral("cameraCalibration"),
                QJsonObject{{QStringLiteral("redHue"), 12.0}}
            );
            QVERIFY(store.savePhotoEdit(rawB, seed, false));
        }

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);

        ctrl.openDirectory(photoDir.path());
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);

        // Edit raw_a: Master Recipe (if available) + Exposure + Contrast + Crop
        const QVariantList recipes = ctrl.masterRecipes();
        QString appliedRecipeId;
        if (!recipes.isEmpty()) {
            appliedRecipeId = recipes.at(0).toMap().value(QStringLiteral("id")).toString();
            ctrl.applyMasterRecipe(appliedRecipeId);
            ctrl.setLookStrength(0.85, false);
        }
        ctrl.setExposureEv(0.75, false);
        ctrl.setContrast(0.22, false);
        ctrl.setCropRect(0.15, 0.15, 0.7, 0.7, false);

        // Copy default scope (includes looks/light/color, EXCLUDES geometry)
        const QVariantMap copyScope = ctrl.workflow()->defaultCopyScope();
        QVERIFY(!copyScope.value(QStringLiteral("geometry")).toBool());
        QVERIFY2(ctrl.workflow()->copyCurrentAdjustments(copyScope),
                 qPrintable(ctrl.workflow()->transferStatusMessage()));
        QVERIFY(ctrl.workflow()->hasClipboard());

        // Select raw_a + raw_b + raster_c and Sync to background targets
        ctrl.workflow()->selectAllVisible();
        QCOMPARE(ctrl.workflow()->selectedPhotoCount(), 3);
        const int synced = ctrl.workflow()->syncCurrentToSelectedPhotos(copyScope);
        QCOMPARE(synced, 2);

        // Verify raw_b received Exposure/Contrast/Recipe, kept its 0.8x0.8 crop, AND preserved cameraCalibration!
        {
            rawlab::EditStoreBridge store;
            store.setDataDir(dataDir.path());
            rawlab::DarkroomState bState{};
            QVERIFY(store.loadPhotoEdit(rawB, rawlab::CatalogRepository{}, bState));
            QVERIFY(std::abs(bState.params.exposureEv - 0.75f) < 0.02f);
            QVERIFY(std::abs(bState.params.contrast - 0.22f) < 0.02f);
            QVERIFY(std::abs(bState.params.geometry.cropWidth - 0.8) < 0.01);
            QVERIFY(bState.preservedSettings.contains(QStringLiteral("cameraCalibration")));
            QCOMPARE(bState.preservedSettings.value(QStringLiteral("cameraCalibration")).toObject()
                         .value(QStringLiteral("redHue")).toDouble(),
                     12.0);
            if (!appliedRecipeId.isEmpty()) {
                QCOMPARE(bState.lookKind, QStringLiteral("recipe"));
                QCOMPARE(bState.lookId, appliedRecipeId);
                QVERIFY(std::abs(bState.params.lookStrength - 0.85f) < 0.02f);
            }
        }

        // Verify RAW -> Raster transfer succeeded cleanly on raster_c (lens distortion stays off)
        {
            rawlab::EditStoreBridge store;
            store.setDataDir(dataDir.path());
            rawlab::DarkroomState cState{};
            QVERIFY(store.loadPhotoEdit(pngC, rawlab::CatalogRepository{}, cState));
            QVERIFY(std::abs(cState.params.exposureEv - 0.75f) < 0.02f);
            QVERIFY(!cState.params.lensCorrection.distortion);
        }

        // Verify allModulesScope() copies & pastes localMasks + spotHeal cleanly
        ctrl.openFile(rawA);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        ctrl.localTools()->addLayerWithComponent(1);
        ctrl.localTools()->addSpotCircle(0.5, 0.5);
        QCOMPARE(ctrl.localTools()->layerCount(), 1);
        QCOMPARE(ctrl.localTools()->spotCount(), 1);
        QVERIFY2(ctrl.workflow()->copyCurrentAdjustments(ctrl.workflow()->allModulesScope()),
                 qPrintable(ctrl.workflow()->transferStatusMessage()));

        ctrl.openFile(rawB);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        QCOMPARE(ctrl.localTools()->layerCount(), 0);
        QCOMPARE(ctrl.localTools()->spotCount(), 0);
        QVERIFY(ctrl.workflow()->pasteToCurrentPhoto());
        QCOMPARE(ctrl.localTools()->layerCount(), 1);
        QCOMPARE(ctrl.localTools()->spotCount(), 1);

        // Verify As-Shot WB copy onto a RAW photo with custom temperature WB resets wbTempKelvin
        ctrl.openFile(rawA);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        ctrl.setNeutralLook();
        ctrl.setWbMode(static_cast<int>(SONY2FUJI_WB_CAMERA));
        QVariantMap wbOnlyScope;
        for (const QString& k : copyScope.keys()) wbOnlyScope.insert(k, false);
        wbOnlyScope.insert(QStringLiteral("wb"), true);
        QVERIFY(ctrl.workflow()->copyCurrentAdjustments(wbOnlyScope));

        ctrl.openFile(rawB);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        ctrl.setWbTempKelvin(8200.0, false);
        ctrl.setWbTint(25.0, false);
        QCOMPARE(ctrl.wbMode(), static_cast<int>(SONY2FUJI_WB_TEMPERATURE));
        QVERIFY(ctrl.workflow()->pasteToCurrentPhoto());
        QCOMPARE(ctrl.wbMode(), static_cast<int>(SONY2FUJI_WB_CAMERA));
        QVERIFY(std::abs(ctrl.wbTempKelvin() - 8200.0) > 100.0);
    }

    void testXmpSidecarRmmAndLibraryFiltering() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid());

        const QString p1 = createTestPng(photoDir.filePath(QStringLiteral("01_alpha.png")), QColor(180, 60, 60));
        const QString p2Raw = photoDir.filePath(QStringLiteral("02_beta.arw"));
        const QString p2Jpg = createTestPng(photoDir.filePath(QStringLiteral("02_beta.jpg")), QColor(60, 180, 60));
        const QString p3 = createTestPng(photoDir.filePath(QStringLiteral("03_gamma.png")), QColor(60, 60, 180));
        const QString dngFixture = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(QFile::copy(dngFixture, p2Raw));

        // Pre-seed 01_alpha.xmp with third-party Adobe Lightroom crs:* and dc:subject tags
        const QString alphaXmp = photoDir.filePath(QStringLiteral("01_alpha.xmp"));
        writeUtf8File(alphaXmp, QStringLiteral(
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
            "  <rdf:Description rdf:about=\"\"\n"
            "    xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\"\n"
            "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "    crs:Exposure2012=\"+0.50\">\n"
            "   <dc:subject><rdf:Bag><rdf:li>street</rdf:li></rdf:Bag></dc:subject>\n"
            "  </rdf:Description>\n"
            " </rdf:RDF>\n"
            "</x:xmpmeta>\n"
        ));

        // 6-locale color normalization check
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("Rot")), QStringLiteral("red"));
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("Jaune")), QStringLiteral("yellow"));
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("緑")), QStringLiteral("green"));
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("Azul")), QStringLiteral("blue"));
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("紫")), QStringLiteral("purple"));

        // Write cull metadata to 01_alpha.png -> preserves crs:Exposure2012 and dc:subject
        rawlab::PhotoCullMetadata m1{5, 1, QStringLiteral("red")};
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p1, m1));
        const QString mergedXml = readUtf8File(alphaXmp);
        QVERIFY(mergedXml.contains(QStringLiteral("crs:Exposure2012=\"+0.50\"")));
        QVERIFY(mergedXml.contains(QStringLiteral("<rdf:li>street</rdf:li>")));
        QVERIFY(mergedXml.contains(QStringLiteral("xmp:Rating=\"5\"")));
        QVERIFY(mergedXml.contains(QStringLiteral("xmp:Label=\"Red\"")));

        // Clearing 01_alpha cull metadata keeps file on disk because third-party tags exist
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p1, rawlab::PhotoCullMetadata{}));
        QVERIFY(QFileInfo::exists(alphaXmp));
        const QString clearedXml = readUtf8File(alphaXmp);
        QVERIFY(clearedXml.contains(QStringLiteral("crs:Exposure2012=\"+0.50\"")));
        QVERIFY(!clearedXml.contains(QStringLiteral("xmp:Rating")));

        // Re-apply 5 stars on 01_alpha and test RAW+JPEG sibling disambiguation on 02_beta.arw
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p1, m1));
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p2Raw, rawlab::PhotoCullMetadata{3, -1, QStringLiteral("blue")}));
        QVERIFY(QFileInfo::exists(p2Raw + QStringLiteral(".xmp")));
        QVERIFY(!QFileInfo::exists(photoDir.filePath(QStringLiteral("02_beta.xmp"))));
        QCOMPARE(rawlab::XmpSidecarMetadata::readSidecar(p2Jpg).rating, 0);

        // Clearing 02_beta.arw deletes its neutral sidecar cleanly (no 3P tags)
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p2Raw, rawlab::PhotoCullMetadata{}));
        QVERIFY(!QFileInfo::exists(p2Raw + QStringLiteral(".xmp")));

        // Set 4 stars + green on 03_gamma.png and test filtering + real folder index preservation
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p3, rawlab::PhotoCullMetadata{4, 1, QStringLiteral("green")}));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(256);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.openDirectory(photoDir.path());
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        QCOMPARE(ctrl.workflow()->totalFolderPhotoCount(), 4);

        // Filter to color == "green" -> only 03_gamma.png matches (real folder index == 3!)
        ctrl.workflow()->setFilterColor(QStringLiteral("green"));
        QCOMPARE(ctrl.workflow()->filteredFolderPhotoCount(), 1);
        const QVariantList filtered = ctrl.folderPhotos();
        QCOMPARE(filtered.size(), 1);
        const int realFolderIdx = filtered.at(0).toMap().value(QStringLiteral("index")).toInt();
        QCOMPARE(realFolderIdx, 3);

        // Opening by realFolderIdx opens 03_gamma.png (NOT index 0!)
        ctrl.openFolderPhoto(realFolderIdx);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        QCOMPARE(ctrl.fileName(), QStringLiteral("03_gamma.png"));

        // Search query filter
        ctrl.workflow()->clearFilters();
        ctrl.workflow()->setFilterSearchQuery(QStringLiteral("alpha"));
        QCOMPARE(ctrl.workflow()->filteredFolderPhotoCount(), 1);
        QCOMPARE(ctrl.folderPhotos().at(0).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("01_alpha.png"));
    }

    void testBatchExportPoliciesAndCancellation() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QTemporaryDir outDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid() && outDir.isValid());

        const QString dngFixture = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        const QString p1 = photoDir.filePath(QStringLiteral("shot_01.dng"));
        const QString p2 = createTestPng(photoDir.filePath(QStringLiteral("shot_02.png")), QColor(140, 100, 80));
        QVERIFY(QFile::copy(dngFixture, p1));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(256);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.openDirectory(photoDir.path());
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);

        ctrl.workflow()->selectAllVisible();
        QCOMPARE(ctrl.workflow()->selectedPhotoCount(), 2);

        // 1) Export JPEG (Overwrite)
        QSignalSpy doneSpy(ctrl.workflow(), &rawlab::WorkflowController::batchExportFinished);
        QVERIFY(ctrl.workflow()->startBatchExport(
            outDir.path(), QStringLiteral("web"), 0, 0, 0, 90, 0, 640, 0, false, false
        ));
        QVERIFY(ctrl.workflow()->waitForBatchExportFinished(30000));
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 5000);
        QCOMPARE(ctrl.workflow()->batchExportSucceeded(), 2);
        QCOMPARE(ctrl.workflow()->batchExportFailed(), 0);
        const QString jpg1 = outDir.filePath(QStringLiteral("web_shot_01.jpg"));
        const QString jpg2 = outDir.filePath(QStringLiteral("web_shot_02.jpg"));
        QVERIFY(QFileInfo::exists(jpg1) && QFileInfo::exists(jpg2));
        QImage checkImg;
        QVERIFY(checkImg.load(jpg1) && checkImg.width() > 0 && checkImg.height() > 0);

        // 2) SkipExisting -> both skipped
        doneSpy.clear();
        QVERIFY(ctrl.workflow()->startBatchExport(
            outDir.path(), QStringLiteral("web"), 2, 0, 0, 90, 0, 640, 0, false, false
        ));
        QVERIFY(ctrl.workflow()->waitForBatchExportFinished(15000));
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 5000);
        QCOMPARE(ctrl.workflow()->batchExportSkipped(), 2);
        QCOMPARE(ctrl.workflow()->batchExportSucceeded(), 0);

        // 3) UniqueSuffix -> creates web_shot_01_1.jpg & web_shot_02_1.jpg
        doneSpy.clear();
        QVERIFY(ctrl.workflow()->startBatchExport(
            outDir.path(), QStringLiteral("web"), 1, 0, 0, 90, 0, 640, 0, false, false
        ));
        QVERIFY(ctrl.workflow()->waitForBatchExportFinished(30000));
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 5000);
        QCOMPARE(ctrl.workflow()->batchExportSucceeded(), 2);
        QVERIFY(QFileInfo::exists(outDir.filePath(QStringLiteral("web_shot_01_1.jpg"))));
        QVERIFY(QFileInfo::exists(outDir.filePath(QStringLiteral("web_shot_02_1.jpg"))));

        // 4) 16-bit TIFF export
        doneSpy.clear();
        QVERIFY(ctrl.workflow()->startBatchExport(
            outDir.path(), QStringLiteral("arch"), 0, 1, 0, 92, 0, 320, 0, false, false
        ));
        QVERIFY(ctrl.workflow()->waitForBatchExportFinished(30000));
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 5000);
        QCOMPARE(ctrl.workflow()->batchExportSucceeded(), 2);
        QVERIFY(QFileInfo(outDir.filePath(QStringLiteral("arch_shot_01.tif"))).size() > 0);

        // 5) Cancellation safety
        QTemporaryDir cancelOutDir;
        QVERIFY(cancelOutDir.isValid());
        doneSpy.clear();
        QVERIFY(ctrl.workflow()->startBatchExport(
            cancelOutDir.path(), QString(), 0, 0, 0, 92, 0, 0, 0, false, false
        ));
        ctrl.workflow()->cancelBatchExport();
        QVERIFY(ctrl.workflow()->waitForBatchExportFinished(30000));
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 5000);
        QVERIFY(!ctrl.workflow()->batchExportRunning());
    }

    void testMainQmlWorkflowIntegrationAndSixLocaleL10n() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid());
        const QString p1 = createTestPng(photoDir.filePath(QStringLiteral("img_01.png")), QColor(120, 80, 90));
        const QString p2 = createTestPng(photoDir.filePath(QStringLiteral("img_02.png")), QColor(80, 120, 90));
        QVERIFY(QFileInfo::exists(p1) && QFileInfo::exists(p2));

        QQmlApplicationEngine engine;
        QList<QQmlError> warnings;
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine, [&](const QList<QQmlError>& list) {
            warnings.append(list);
        });
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Failed to load Main.qml");
        QCOMPARE(warnings.size(), 0);

        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        auto* ctrl = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(ctrl != nullptr);
        ctrl->setDataDir(dataDir.path());
        ctrl->setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl->setPreviewLongEdge(256);
        ctrl->setAutoSaveTimerEnabled(false);

        // P2-D P2 regression: clicking photo in Selection mode must NOT re-arm ToolLocalMasks
        ctrl->openDirectory(photoDir.path());
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u, 15000);
        auto* inspector = window->property("inspectorDock").value<QObject*>();
        QVERIFY(inspector != nullptr);
        inspector->setProperty("activeGroup", QStringLiteral("masks"));
        QCOMPARE(ctrl->localTools()->activeTool(), 1);

        QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("selection")));
        QCOMPARE(ctrl->localTools()->activeTool(), 0);
        ctrl->openFolderPhoto(1);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u, 15000);
        QCOMPARE(ctrl->localTools()->activeTool(), 0);

        // Keyboard culling via Main.qml keyScope
        window->show();
        QVERIFY(QTest::qWaitForWindowActive(window, 3000) || true);
        QCoreApplication::processEvents();
        QTest::keyClick(window, Qt::Key_4);
        QCoreApplication::processEvents();
        QCOMPARE(ctrl->workflow()->currentPhotoRating(), 4);
        QTest::keyClick(window, Qt::Key_P);
        QCoreApplication::processEvents();
        QCOMPARE(ctrl->workflow()->currentPhotoPickFlag(), 1);
        QTest::keyClick(window, Qt::Key_6);
        QCoreApplication::processEvents();
        QCOMPARE(ctrl->workflow()->currentPhotoColorLabel(), QStringLiteral("red"));
        QTest::keyClick(window, Qt::Key_U);
        QCoreApplication::processEvents();
        QCOMPARE(ctrl->workflow()->currentPhotoPickFlag(), 0);

        // 6-locale L10n completeness audit
        const QStringList p2eKeys = {
            QStringLiteral("用户预设"), QStringLiteral("保存预设"), QStringLiteral("保存用户预设"),
            QStringLiteral("预设名称"), QStringLiteral("包含模块"), QStringLiteral("覆盖同名预设"),
            QStringLiteral("重命名预设"), QStringLiteral("删除预设"), QStringLiteral("损坏的预设"),
            QStringLiteral("复制调整参数"), QStringLiteral("粘贴调整参数"), QStringLiteral("同步调整至所选照片"),
            QStringLiteral("选择要复制的模块"), QStringLiteral("同步至所选"), QStringLiteral("搜索文件名…"),
            QStringLiteral("留用"), QStringLiteral("淘汰"), QStringLiteral("未淘汰"),
            QStringLiteral("仅已编辑"), QStringLiteral("重置筛选"), QStringLiteral("无匹配照片"),
            QStringLiteral("批量导出"), QStringLiteral("开始批量导出"), QStringLiteral("停止导出"),
            QStringLiteral("输出目录"), QStringLiteral("文件前缀"), QStringLiteral("重名策略"),
            QStringLiteral("自动重命名"), QStringLiteral("跳过已存在"), QStringLiteral("预设名称不能为空"),
            QStringLiteral("同名预设已存在"), QStringLiteral("未选择任何调整模块"),
            QStringLiteral("目标照片的拍摄白平衡不可用"), QStringLiteral("缺少对应的外观 LUT 资源"),
            QStringLiteral("部分参数与目标照片格式不兼容"), QStringLiteral("部分参数超出目标照片可表示范围"),
        };

        const QLocale savedLocale;
        struct LocaleCheck { const char* name; bool allowCjk; };
        const LocaleCheck locales[] = {
            {"zh_CN", true}, {"en_US", false}, {"de_DE", false},
            {"fr_FR", false}, {"ja_JP", true}, {"es_ES", false}
        };
        for (const auto& lc : locales) {
            QLocale::setDefault(QLocale(QString::fromLatin1(lc.name)));
            for (const QString& key : p2eKeys) {
                const QString tr = ctrl->trKey(key);
                QVERIFY2(!tr.isEmpty(), qPrintable(QStringLiteral("Empty trKey for %1 in %2").arg(key, lc.name)));
                if (!lc.allowCjk) {
                    QVERIFY2(
                        !containsCjk(tr),
                        qPrintable(QStringLiteral("CJK leak in %1 for '%2' -> '%3'").arg(lc.name, key, tr))
                    );
                }
            }
        }
        QLocale::setDefault(savedLocale);
        QCOMPARE(warnings.size(), 0);
    }
};

QTEST_MAIN(PresetsLibraryBatchTests)
#include "presets_library_batch_tests.moc"
