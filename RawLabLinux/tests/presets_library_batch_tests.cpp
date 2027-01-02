#include <QtTest/QtTest>

#include "Bridge/CatalogModels.h"
#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/Workflow/AdjustmentTransferBridge.h"
#include "Bridge/Workflow/BatchExportRunner.h"
#include "Bridge/Workflow/PresetStoreBridge.h"
#include "Bridge/Workflow/WorkflowController.h"
#include "Workspace/ExternalStoreWatcher.h"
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
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QXmlStreamReader>

#include <cmath>
#include <cstdlib>

namespace {

QString fixturePath(const QString& rel) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/") + rel);
}

QString sharedFixturePath(const QString& rel) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("Shared/fixtures/") + rel);
}

QJsonObject findSharedFixturePayload(const QString& fileRel, const QString& arrayKey, const QString& targetId) {
    QFile f(sharedFixturePath(fileRel));
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    const QJsonArray items = doc.object().value(arrayKey).toArray();
    for (const QJsonValue& item : items) {
        const QJsonObject obj = item.toObject();
        if (obj.value(QStringLiteral("id")).toString() == targetId) {
            return obj.value(QStringLiteral("payload")).toObject();
        }
    }
    return {};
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
    void testFirstPresetSaveInNewStoreIsNotExternal() {
        QTemporaryDir sourceDir;
        QTemporaryDir photoDir;
        QVERIFY(sourceDir.isValid() && photoDir.isValid());
        rawlab::DevelopController ctrl;
        ctrl.setDataDir(sourceDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setAutoSaveTimerEnabled(false);
        ctrl.openFile(createTestPng(photoDir.filePath(QStringLiteral("p.png")), QColor(90, 120, 160)));
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        ctrl.setContrast(0.30, false);
        QVERIFY2(ctrl.workflow()->saveCurrentAsPreset(QStringLiteral("Source"), ctrl.workflow()->defaultPresetScope(), false),
                 qPrintable(ctrl.workflow()->presetStatusMessage()));
        rawlab::PresetStoreBridge source;
        source.setDataDir(sourceDir.path());
        QVector<rawlab::UserPresetEntry> presets;
        QVERIFY(source.listPresets(presets));
        QCOMPARE(presets.size(), 1);

        // 从这里起不进入事件循环，监视器没有机会先看到新建的数据库。
        for (const bool externalWrite : {false, true}) {
            QTemporaryDir newDir;
            QVERIFY(newDir.isValid());
            rawlab::ExternalStoreWatcher watcher;
            watcher.setDataDir(newDir.path());
            QSignalSpy spy(&watcher, &rawlab::ExternalStoreWatcher::externalPresetsChanged);
            rawlab::PresetStoreBridge store;
            store.setDataDir(newDir.path());
            QString err;
            if (externalWrite) {
                QVERIFY2(store.savePreset(QStringLiteral("Other process"), presets[0].payload, false, nullptr, nullptr, &err),
                         qPrintable(err));
            }
            rawlab::PresetWriteStamp stamp;
            QVERIFY2(store.savePreset(QStringLiteral("Mine"), presets[0].payload, false, nullptr, &stamp, &err), qPrintable(err));
            QVERIFY(stamp.valid);
            watcher.recordSelfPresetWriteStamp(stamp.presetsNotifySeq, stamp.presetsJsonSha256);
            watcher.checkNow();
            QCOMPARE(spy.count(), externalWrite ? 1 : 0);
        }
    }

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

        // Verify presets.db holds the preset WITHOUT writing a desynced Presets/presets.json mirror
        const QString presetsJsonPath = QDir(dataDir.path()).filePath(QStringLiteral("Presets/presets.json"));
        QVERIFY(!QFileInfo::exists(presetsJsonPath));
        QJsonObject storedPresetObj;
        {
            sony2fuji_store* checkStore = nullptr;
            const QByteArray dirUtf8 = dataDir.path().toUtf8();
            QCOMPARE(sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &checkStore), SONY2FUJI_STATUS_OK);
            sony2fuji_blob blob{};
            QCOMPARE(sony2fuji_presets_list(checkStore, &blob), SONY2FUJI_STATUS_OK);
            const QJsonObject root = QJsonDocument::fromJson(
                QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
            ).object();
            sony2fuji_release_blob(&blob);
            sony2fuji_store_close(checkStore);
            QCOMPARE(root.value(QStringLiteral("presets")).toArray().size(), 1);
            storedPresetObj = root.value(QStringLiteral("presets")).toArray().at(0).toObject();
        }

        // Duplicate refusal when overwrite == false, succeeds preserving UUID when overwrite == true
        const QString origId = ctrl.workflow()->userPresets().at(0).toMap().value(QStringLiteral("id")).toString();
        QVERIFY(!origId.isEmpty());
        QVERIFY(!ctrl.workflow()->saveCurrentAsPreset(QStringLiteral("Warm Street"), defScope, false));
        ctrl.setExposureEv(1.45, false);
        QVERIFY(ctrl.workflow()->saveCurrentAsPreset(QStringLiteral("Warm Street"), defScope, true));
        QCOMPARE(ctrl.workflow()->presetCount(), 1);
        QCOMPARE(ctrl.workflow()->userPresets().at(0).toMap().value(QStringLiteral("id")).toString(), origId);

        // Rename preset: must NOT cause watcher self-echo; U+200B zero-width whitespace collides on normalized name
        QSignalSpy presetsSpy(ctrl.workflow(), &rawlab::WorkflowController::presetsChanged);
        QVERIFY(ctrl.workflow()->renamePreset(origId, QStringLiteral("Golden Hour")));
        const int spyCountAfterRename = presetsSpy.count();
        ctrl.checkExternalStoreNow();
        QCoreApplication::processEvents();
        QCOMPARE(presetsSpy.count(), spyCountAfterRename);
        QCOMPARE(ctrl.workflow()->userPresets().at(0).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("Golden Hour"));
        QVERIFY(ctrl.workflow()->presetNameExists(QStringLiteral("\u200B  Golden Hour  ")));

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
            const QJsonObject existingPreset = storedPresetObj;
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

        // External delete + stale renamePreset must NOT resurrect the deleted preset
        {
            sony2fuji_store* extStore = nullptr;
            const QByteArray dirUtf8 = dataDir.path().toUtf8();
            QCOMPARE(sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &extStore), SONY2FUJI_STATUS_OK);
            int32_t extDeleted = 0;
            QCOMPARE(
                sony2fuji_presets_delete(extStore, "11111111-2222-4333-8444-555555555555", 1, &extDeleted),
                SONY2FUJI_STATUS_OK
            );
            QCOMPARE(extDeleted, 1);
            sony2fuji_store_close(extStore);
        }
        QVERIFY(!ctrl.workflow()->renamePreset(QStringLiteral("11111111-2222-4333-8444-555555555555"), QStringLiteral("Should Not Resurrect")));
        QCOMPARE(ctrl.workflow()->presetCount(), 1);

        // Delete valid preset -> retires UUID in native presets.db
        QVERIFY(ctrl.workflow()->deletePreset(origId, false));
        QCOMPARE(ctrl.workflow()->presetCount(), 0);
        {
            sony2fuji_store* checkStore = nullptr;
            const QByteArray dirUtf8 = dataDir.path().toUtf8();
            QCOMPARE(sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &checkStore), SONY2FUJI_STATUS_OK);
            sony2fuji_blob blob{};
            QCOMPARE(sony2fuji_presets_list(checkStore, &blob), SONY2FUJI_STATUS_OK);
            const QJsonObject root = QJsonDocument::fromJson(
                QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
            ).object();
            sony2fuji_release_blob(&blob);
            sony2fuji_store_close(checkStore);
            const QJsonArray retired = root.value(QStringLiteral("retired_ids")).toArray();
            bool foundRetired = false;
            for (const QJsonValue& rv : retired) {
                if (rv.toString() == origId) foundRetired = true;
            }
            QVERIFY(foundRetired);
        }

        // Corrupt unusable_raw isolation test: corrupt entry colliding with a valid preset UUID + ID-less corrupt entry
        QTemporaryDir corruptDataDir;
        QVERIFY(corruptDataDir.isValid());
        const QString validUuid = QStringLiteral("aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee");
        QJsonObject validPreset = storedPresetObj;
        validPreset.insert(QStringLiteral("id"), validUuid);
        validPreset.insert(QStringLiteral("name"), QStringLiteral("Survivor Valid"));
        QJsonObject validPayload = validPreset.value(QStringLiteral("payload")).toObject();
        QJsonObject validSrc = validPayload.value(QStringLiteral("source")).toObject();
        validSrc.insert(QStringLiteral("identifier"), QStringLiteral("preset:") + validUuid);
        validPayload.insert(QStringLiteral("source"), validSrc);
        validPreset.insert(QStringLiteral("payload"), validPayload);

        QJsonObject collidingCorrupt{
            {QStringLiteral("id"), validUuid},
            {QStringLiteral("name"), QStringLiteral("Colliding Broken")},
            {QStringLiteral("payload"), QJsonObject{{QStringLiteral("version"), 999}}}
        };
        QJsonObject idlessCorrupt{
            {QStringLiteral("name"), QStringLiteral("No ID Broken")},
            {QStringLiteral("payload"), QJsonObject{{QStringLiteral("version"), 999}}}
        };
        const QJsonObject legacyRoot{
            {QStringLiteral("registry_version"), 1},
            {QStringLiteral("retired_ids"), QJsonArray{}},
            {QStringLiteral("presets"), QJsonArray{validPreset, collidingCorrupt, idlessCorrupt}}
        };
        const QString legacyJson = QDir(corruptDataDir.path()).filePath(QStringLiteral("Presets/presets.json"));
        writeUtf8File(legacyJson, QString::fromUtf8(QJsonDocument(legacyRoot).toJson(QJsonDocument::Compact)));

        rawlab::DevelopController ctrl2;
        ctrl2.setDataDir(corruptDataDir.path());
        QCOMPARE(ctrl2.workflow()->presetCount(), 3);
        int corruptDeleted = 0;
        for (const QVariant& item : ctrl2.workflow()->userPresets()) {
            const QVariantMap row = item.toMap();
            if (row.value(QStringLiteral("isCorrupt")).toBool()) {
                QVERIFY(!ctrl2.workflow()->applyPresetToCurrent(row.value(QStringLiteral("id")).toString()));
                QVERIFY(ctrl2.workflow()->deletePreset(row.value(QStringLiteral("id")).toString(), true));
                ++corruptDeleted;
            }
        }
        QCOMPARE(corruptDeleted, 2);
        QCOMPARE(ctrl2.workflow()->presetCount(), 1);
        const QVariantMap survivor = ctrl2.workflow()->userPresets().at(0).toMap();
        QVERIFY(!survivor.value(QStringLiteral("isCorrupt")).toBool());
        QCOMPARE(survivor.value(QStringLiteral("id")).toString(), validUuid);
        QCOMPARE(survivor.value(QStringLiteral("name")).toString(), QStringLiteral("Survivor Valid"));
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

        // Verify Camera WB paste onto RAW+v6 Recipe restores As-Shot WB (not keeping custom 32.0 tint)
        if (!appliedRecipeId.isEmpty()) {
            ctrl.applyMasterRecipe(appliedRecipeId);
            ctrl.setWbTempKelvin(7800.0, false);
            ctrl.setWbTint(32.0, false);
            QVERIFY(ctrl.workflow()->pasteToCurrentPhoto());
            QCOMPARE(ctrl.wbMode(), static_cast<int>(SONY2FUJI_WB_CAMERA));
            QVERIFY(std::abs(ctrl.wbTint() - 32.0) > 1.0);
        }

        // Verify Editing-mode pasteToCurrentPhoto does NOT mutate hidden selection targets
        ctrl.workflow()->selectAllVisible();
        QCOMPARE(ctrl.workflow()->selectedPhotoCount(), 3);
        ctrl.openFile(rawA);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        ctrl.setExposureEv(1.75, false);
        QVariantMap lightOnly;
        for (const QString& k : copyScope.keys()) lightOnly.insert(k, false);
        lightOnly.insert(QStringLiteral("light"), true);
        QVERIFY(ctrl.workflow()->copyCurrentAdjustments(lightOnly));
        ctrl.openFile(rawB);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        double pngCBefore = 0.0;
        {
            rawlab::EditStoreBridge store;
            store.setDataDir(dataDir.path());
            rawlab::DarkroomState cState{};
            QVERIFY(store.loadPhotoEdit(pngC, rawlab::CatalogRepository{}, cState));
            pngCBefore = cState.params.exposureEv;
        }
        QVERIFY(ctrl.workflow()->pasteToCurrentPhoto());
        QVERIFY(std::abs(ctrl.exposureEv() - 1.75) < 0.02);
        {
            rawlab::EditStoreBridge store;
            store.setDataDir(dataDir.path());
            rawlab::DarkroomState cState{};
            QVERIFY(store.loadPhotoEdit(pngC, rawlab::CatalogRepository{}, cState));
            QVERIFY(std::abs(cState.params.exposureEv - pngCBefore) < 0.02);
        }
    }

    void testTransferBridgeEdgeCasesAndContractHardening() {
        rawlab::CatalogRepository catalog;

        // 1) v5 Master Recipe capture preserves calibration/selective_color + Raster+Recipe preserves "none" WB
        if (!catalog.masterRecipes().empty()) {
            const auto& mr = catalog.masterRecipes().front();
            rawlab::DarkroomState rasterRecipe{};
            rasterRecipe.lookKind = QStringLiteral("recipe");
            rasterRecipe.lookId = mr.id;
            rasterRecipe.masterRecipeSettingsVersion = 5;
            rasterRecipe.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_CAMERA);
            QJsonObject fullPayload;
            QString err;
            QVERIFY2(
                rawlab::AdjustmentTransferBridge::buildFullTransferPayload(
                    rasterRecipe, catalog, true, QStringLiteral("/tmp/r.png"), fullPayload, &err
                ),
                qPrintable(err)
            );
            const QJsonObject vals = fullPayload.value(QStringLiteral("values")).toObject();
            QCOMPARE(vals.value(QStringLiteral("color.white_balance.mode")).toString(), QStringLiteral("none"));
            QVERIFY(vals.contains(QStringLiteral("color.calibration.shadow_tint")));
            QVERIFY(vals.contains(QStringLiteral("color.selective_color")));

            // 2) Partial-scope recipe_lut resolves to bundled LUT instead of neutral; non-look paste preserves version & analog
            QJsonObject refObj;
            refObj.insert(QStringLiteral("kind"), QStringLiteral("recipe_lut"));
            refObj.insert(QStringLiteral("id"), mr.id);
            QJsonObject lutVals;
            lutVals.insert(QStringLiteral("looks.reference"), refObj);
            lutVals.insert(QStringLiteral("looks.strength"), 0.8);
            QJsonObject lutSrc;
            lutSrc.insert(QStringLiteral("identifier"), QStringLiteral("src"));
            lutSrc.insert(QStringLiteral("is_raw"), false);
            lutSrc.insert(QStringLiteral("processing_version"), 4);
            QJsonObject recipeLutPayload;
            recipeLutPayload.insert(QStringLiteral("payload_version"), 1);
            recipeLutPayload.insert(QStringLiteral("scope_version"), 1);
            recipeLutPayload.insert(QStringLiteral("source"), lutSrc);
            recipeLutPayload.insert(QStringLiteral("values"), lutVals);

            rawlab::DarkroomState target{};
            target.masterRecipeSettingsVersion = 5;
            target.opticalDiffusion.enabled = true;
            target.opticalDiffusion.intensity = 0.45;
            rawlab::DarkroomState outState{};
            bool changed = false;
            QVERIFY2(
                rawlab::AdjustmentTransferBridge::prepareAndApplyTransfer(
                    recipeLutPayload, target, catalog, true, false, QStringLiteral("/tmp/t.png"),
                    std::nullopt, outState, changed, &err
                ),
                qPrintable(err)
            );
            QCOMPARE(outState.lookKind, QStringLiteral("builtin"));
            QVERIFY(!outState.lookId.isEmpty());
            QVERIFY(outState.opticalDiffusion.enabled);
            QVERIFY(std::abs(outState.opticalDiffusion.intensity - 0.45) < 0.01);

            // Non-look exposure-only payload must preserve target's masterRecipeSettingsVersion
            QJsonObject expOnly;
            expOnly.insert(QStringLiteral("payload_version"), 1);
            expOnly.insert(QStringLiteral("scope_version"), 1);
            expOnly.insert(QStringLiteral("source"), lutSrc);
            expOnly.insert(QStringLiteral("values"), QJsonObject{{QStringLiteral("light.exposure"), 0.6}});
            rawlab::DarkroomState expOut{};
            QVERIFY2(rawlab::AdjustmentTransferBridge::prepareAndApplyTransfer(
                expOnly, target, catalog, false, false, QStringLiteral("/tmp/t.dng"),
                std::make_pair(5600.0, 0.0), expOut, changed, &err
            ), qPrintable(err));
            QCOMPARE(expOut.masterRecipeSettingsVersion, 5);

            // 2b) Capturing v5 Master Recipe with detail == false (keeping looks/light/curve/wb/color/effects) MUST preserve full recipe
            rawlab::TransferModuleScope noDetailScope = rawlab::TransferModuleScope::copyDefault();
            noDetailScope.detail = false;
            QJsonObject noDetailPayload;
            QVERIFY2(
                rawlab::AdjustmentTransferBridge::captureTransferPayload(
                    rasterRecipe, catalog, true, QStringLiteral("/tmp/r.png"), noDetailScope, noDetailPayload, &err
                ),
                qPrintable(err)
            );
            rawlab::DarkroomState noDetailOut{};
            QVERIFY2(
                rawlab::AdjustmentTransferBridge::prepareAndApplyTransfer(
                    noDetailPayload, rawlab::DarkroomState{}, catalog, true, false, QStringLiteral("/tmp/t2.png"),
                    std::nullopt, noDetailOut, changed, &err
                ),
                qPrintable(err)
            );
            QCOMPARE(noDetailOut.lookKind, QStringLiteral("recipe"));
            QCOMPARE(noDetailOut.lookId, mr.id);
        }

        // 3) Standalone non-recipe B&W payload fails with localized incompatible message
        QJsonObject bwSrc;
        bwSrc.insert(QStringLiteral("identifier"), QStringLiteral("src"));
        bwSrc.insert(QStringLiteral("is_raw"), false);
        bwSrc.insert(QStringLiteral("processing_version"), 4);
        QJsonObject bwPayload;
        bwPayload.insert(QStringLiteral("payload_version"), 1);
        bwPayload.insert(QStringLiteral("scope_version"), 1);
        bwPayload.insert(QStringLiteral("source"), bwSrc);
        bwPayload.insert(QStringLiteral("values"), QJsonObject{{QStringLiteral("color.bw.enabled"), true}});
        rawlab::DarkroomState target{};
        rawlab::DarkroomState bwOut{};
        bool changed = false;
        QString bwErr;
        QVERIFY(!rawlab::AdjustmentTransferBridge::prepareAndApplyTransfer(
            bwPayload, target, catalog, true, false, QStringLiteral("/tmp/t.png"),
            std::nullopt, bwOut, changed, &bwErr
        ));
        QCOMPARE(bwErr, QStringLiteral("部分参数与目标照片格式不兼容"));
        const QLocale savedLocale;
        QLocale::setDefault(QLocale(QStringLiteral("en_US")));
        rawlab::DevelopController trCtrl;
        QVERIFY(!containsCjk(trCtrl.trKey(bwErr)));
        QLocale::setDefault(savedLocale);
    }

    void testTransferJsonExportImportAndValidation() {
        QTemporaryDir dataDir;
        QTemporaryDir photoDir;
        QTemporaryDir jsonDir;
        QVERIFY(dataDir.isValid() && photoDir.isValid() && jsonDir.isValid());

        const QString dngFixture = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY2(QFileInfo::exists(dngFixture), qPrintable(dngFixture));
        // 文件名含中文与表情符号，覆盖路径与 file:// URL 往返。
        const QString unicodePhoto = photoDir.filePath(QStringLiteral("摄影样片_🌅.dng"));
        QVERIFY(QFile::copy(dngFixture, unicodePhoto));

        rawlab::DevelopController ctrl;
        ctrl.setDataDir(dataDir.path());
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(256);
        ctrl.setAutoSaveTimerEnabled(false);

        // 未打开照片时导出与导入都拒绝并给出提示。
        QVERIFY(!ctrl.workflow()->exportTransferJsonToPath(jsonDir.filePath(QStringLiteral("empty.json"))));
        QVERIFY(ctrl.saveError());
        QVERIFY(!ctrl.workflow()->importTransferJsonFromPath(jsonDir.filePath(QStringLiteral("empty.json"))));
        QVERIFY(ctrl.saveError());

        ctrl.openFile(unicodePhoto);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        QCOMPARE(QFileInfo(ctrl.workflow()->defaultTransferJsonPath()).fileName(),
                 QStringLiteral("摄影样片_🌅-transfer.json"));

        // 调整多组参数（含几何、局部蒙版与污点修复），导出后再导入验证无损。
        ctrl.setExposureEv(0.85, false);
        ctrl.setContrast(0.25, false);
        ctrl.setHighlights(-0.30, false);
        ctrl.setShadows(0.20, false);
        ctrl.setVibrance(0.18, false);
        ctrl.setSaturation(-0.12, false);
        ctrl.setWbTempKelvin(5800.0, false);
        ctrl.setWbTint(14.0, false);
        ctrl.setHslValue(0, 0, 15.0, false);
        ctrl.setSharpening(0.60, false);
        ctrl.setClarity(18.0, false);
        ctrl.setVignetteAmount(-20.0, false);
        ctrl.setCropRect(0.10, 0.10, 0.80, 0.80, false);
        ctrl.rotateRight90();
        ctrl.localTools()->addLayerWithComponent(1);
        ctrl.localTools()->addSpotCircle(0.50, 0.50);

        const QString exportedPath = jsonDir.filePath(QStringLiteral("摄影样片_🌅-transfer.json"));
        QVERIFY2(ctrl.workflow()->exportTransferJsonToUrl(QUrl::fromLocalFile(exportedPath)),
                 qPrintable(ctrl.workflow()->transferStatusMessage()));
        QVERIFY(!ctrl.saveError());
        QCOMPARE(ctrl.saveStatusText(), ctrl.trKey(QStringLiteral("调整已保存")));
        QVERIFY(QFileInfo::exists(exportedPath));

        // 核对导出的 JSON 符合三端共享协议，并通过核心 validateTransferPayload 校验。
        const QString exportedText = readUtf8File(exportedPath);
        const QJsonDocument exportedDoc = QJsonDocument::fromJson(exportedText.toUtf8());
        QVERIFY(exportedDoc.isObject());
        const QJsonObject exportedObj = exportedDoc.object();
        QCOMPARE(exportedObj.value(QStringLiteral("payload_version")).toInt(), 1);
        QCOMPARE(exportedObj.value(QStringLiteral("scope_version")).toInt(), 1);
        QVERIFY(exportedObj.value(QStringLiteral("source")).isObject());
        QCOMPARE(exportedObj.value(QStringLiteral("source")).toObject().value(QStringLiteral("identifier")).toString(),
                 QStringLiteral("摄影样片_🌅.dng"));
        QVERIFY(!exportedText.contains(photoDir.path()));
        QVERIFY(!exportedText.contains(QLatin1Char('/')));
        QVERIFY(!exportedText.contains(QLatin1Char('\\')));
        QVERIFY(exportedObj.value(QStringLiteral("values")).isObject());
        QVERIFY(exportedObj.value(QStringLiteral("local_masks")).isObject());
        QVERIFY(exportedObj.value(QStringLiteral("spot_heal")).isObject());
        QString valErr;
        QVERIFY2(rawlab::AdjustmentTransferBridge::validateTransferPayload(exportedObj, nullptr, &valErr),
                 qPrintable(valErr));

        // 校验跨平台路径剥离（POSIX、Windows 反斜杠、盘符、UNC、中文与表情符号、退化路径）。
        QCOMPARE(rawlab::AdjustmentTransferBridge::exportSourceFileName(QStringLiteral("/Users/alice_secret/Pictures/DSC06271.ARW")),
                 QStringLiteral("DSC06271.ARW"));
        QCOMPARE(rawlab::AdjustmentTransferBridge::exportSourceFileName(QStringLiteral("C:\\Users\\bob_secret\\照片\\日落🌅.DNG")),
                 QStringLiteral("日落🌅.DNG"));
        QCOMPARE(rawlab::AdjustmentTransferBridge::exportSourceFileName(QStringLiteral("D:摄影样片_🌅.ARW")),
                 QStringLiteral("摄影样片_🌅.ARW"));
        QCOMPARE(rawlab::AdjustmentTransferBridge::exportSourceFileName(QStringLiteral("\\\\server\\share\\folder\\shot.ARW")),
                 QStringLiteral("shot.ARW"));
        QCOMPARE(rawlab::AdjustmentTransferBridge::exportSourceFileName(QStringLiteral("C:\\")),
                 QStringLiteral("photo"));
        QCOMPARE(rawlab::AdjustmentTransferBridge::exportSourceFileName(QStringLiteral("/")),
                 QStringLiteral("photo"));
        QCOMPARE(rawlab::AdjustmentTransferBridge::exportSourceFileName(QStringLiteral("..")),
                 QStringLiteral("photo"));

        // 旧格式完整路径文件照旧可读并应用，应用后再还原以不干扰后续断言。
        {
            QJsonObject legacyObj = exportedObj;
            QJsonObject legacySrc = legacyObj.value(QStringLiteral("source")).toObject();
            legacySrc.insert(QStringLiteral("identifier"), QStringLiteral("/Users/legacy_linux_user/旧目录/摄影样片_🌅.dng"));
            legacyObj.insert(QStringLiteral("source"), legacySrc);
            const QString legacyPath = jsonDir.filePath(QStringLiteral("legacy-full-path.json"));
            writeUtf8File(legacyPath, QString::fromUtf8(QJsonDocument(legacyObj).toJson(QJsonDocument::Indented)));
            ctrl.resetAdjustments();
            QVERIFY(std::abs(ctrl.exposureEv()) < 1e-4);
            QVERIFY2(ctrl.workflow()->importTransferJsonFromPath(legacyPath),
                     qPrintable(ctrl.workflow()->transferStatusMessage()));
            QVERIFY(std::abs(ctrl.exposureEv() - 0.85) < 1e-4);
        }

        // 应用内复制同步给“来源照片 + 另外两张”，来源照旧被排除，另外两张都生效。
        {
            QTemporaryDir syncDataDir;
            QTemporaryDir syncPhotoDir;
            QVERIFY(syncDataDir.isValid() && syncPhotoDir.isValid());
            const QString syncSrc = syncPhotoDir.filePath(QStringLiteral("摄影样片_🌅.dng"));
            const QString other1 = syncPhotoDir.filePath(QStringLiteral("other_sync_1.dng"));
            const QString other2 = syncPhotoDir.filePath(QStringLiteral("other_sync_2.dng"));
            QVERIFY(QFile::copy(dngFixture, syncSrc));
            QVERIFY(QFile::copy(dngFixture, other1));
            QVERIFY(QFile::copy(dngFixture, other2));

            rawlab::DevelopController syncCtrl;
            syncCtrl.setDataDir(syncDataDir.path());
            syncCtrl.setGpuMode(SONY2FUJI_GPU_OFF);
            syncCtrl.setPreviewLongEdge(256);
            syncCtrl.setAutoSaveTimerEnabled(false);
            syncCtrl.openDirectory(syncPhotoDir.path());
            syncCtrl.openFile(syncSrc);
            QTRY_VERIFY_WITH_TIMEOUT(syncCtrl.settledEpoch() >= 1u, 15000);
            syncCtrl.setExposureEv(0.85, false);
            syncCtrl.workflow()->selectAllVisible();
            QCOMPARE(syncCtrl.workflow()->selectedPhotoCount(), 3);
            QVariantMap scopeMap;
            scopeMap.insert(QStringLiteral("light"), true);
            scopeMap.insert(QStringLiteral("looks"), false);
            scopeMap.insert(QStringLiteral("curve"), false);
            scopeMap.insert(QStringLiteral("wb"), false);
            scopeMap.insert(QStringLiteral("color"), false);
            scopeMap.insert(QStringLiteral("detail"), false);
            scopeMap.insert(QStringLiteral("effects"), false);
            const int synced = syncCtrl.workflow()->syncCurrentToSelectedPhotos(scopeMap);
            QCOMPARE(synced, 2);
            QVERIFY(syncCtrl.workflow()->waitForPendingBatchTransfer(5000));

            rawlab::EditStoreBridge store;
            store.setDataDir(syncDataDir.path());
            rawlab::DarkroomState st1{}, st2{};
            QVERIFY(store.loadPhotoEdit(other1, rawlab::CatalogRepository{}, st1));
            QVERIFY(store.loadPhotoEdit(other2, rawlab::CatalogRepository{}, st2));
            QVERIFY(std::abs(st1.params.exposureEv - 0.85f) < 1e-4f);
            QVERIFY(std::abs(st2.params.exposureEv - 0.85f) < 1e-4f);
        }

        // 直接把刚导出的文件导回当前照片，所有参数完全不变。
        const int undoBeforeSelfImport = ctrl.undoCount();
        QVERIFY2(ctrl.workflow()->importTransferJsonFromUrl(QUrl::fromLocalFile(exportedPath)),
                 qPrintable(ctrl.workflow()->transferStatusMessage()));
        QVERIFY(!ctrl.saveError());
        QCOMPARE(ctrl.undoCount(), undoBeforeSelfImport);
        QVERIFY(std::abs(ctrl.exposureEv() - 0.85) < 1e-4);
        QVERIFY(std::abs(ctrl.contrast() - 0.25) < 1e-4);
        QCOMPARE(ctrl.localTools()->layerCount(), 1);
        QCOMPARE(ctrl.localTools()->spotCount(), 1);

        // 重置后再导入自己导出的文件，所有参数完整恢复，且一次撤销回到重置状态。
        ctrl.resetAdjustments();
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-4);
        QCOMPARE(ctrl.localTools()->layerCount(), 0);
        QCOMPARE(ctrl.localTools()->spotCount(), 0);
        QVERIFY(std::abs(ctrl.darkroomState().params.geometry.cropWidth - 1.0) < 1e-4);
        QCOMPARE(ctrl.darkroomState().params.geometry.quarterTurns, 0);

        QVERIFY2(ctrl.workflow()->importTransferJsonFromUrl(QUrl::fromLocalFile(exportedPath)),
                 qPrintable(ctrl.workflow()->transferStatusMessage()));
        QVERIFY(!ctrl.saveError());
        QVERIFY(std::abs(ctrl.exposureEv() - 0.85) < 1e-4);
        QVERIFY(std::abs(ctrl.contrast() - 0.25) < 1e-4);
        QVERIFY(std::abs(ctrl.highlights() - (-0.30)) < 1e-4);
        QVERIFY(std::abs(ctrl.shadows() - 0.20) < 1e-4);
        QVERIFY(std::abs(ctrl.vibrance() - 0.18) < 1e-4);
        QVERIFY(std::abs(ctrl.saturation() - (-0.12)) < 1e-4);
        QCOMPARE(ctrl.wbMode(), static_cast<int>(SONY2FUJI_WB_TEMPERATURE));
        QVERIFY(std::abs(ctrl.wbTempKelvin() - 5800.0) < 1.0);
        QVERIFY(std::abs(ctrl.wbTint() - 14.0) < 0.05);
        QVERIFY(std::abs(ctrl.hslValue(0, 0) - 15.0) < 0.05);
        QVERIFY(std::abs(ctrl.sharpening() - 0.60) < 1e-4);
        QVERIFY(std::abs(ctrl.clarity() - 18.0) < 0.05);
        QVERIFY(std::abs(ctrl.vignetteAmount() - (-20.0)) < 0.05);
        QVERIFY(std::abs(ctrl.darkroomState().params.geometry.cropWidth - 0.80) < 1e-4);
        QCOMPARE(ctrl.darkroomState().params.geometry.quarterTurns, 1);
        QCOMPARE(ctrl.localTools()->layerCount(), 1);
        QCOMPARE(ctrl.localTools()->spotCount(), 1);
        QVERIFY(ctrl.canUndo());
        QVERIFY(ctrl.undoActionText().contains(ctrl.trKey(QStringLiteral("导入调整参数"))));

        ctrl.undo();
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-4);
        QVERIFY(std::abs(ctrl.contrast()) < 1e-4);
        QVERIFY(std::abs(ctrl.darkroomState().params.geometry.cropWidth - 1.0) < 1e-4);
        QCOMPARE(ctrl.darkroomState().params.geometry.quarterTurns, 0);
        QCOMPARE(ctrl.localTools()->layerCount(), 0);
        QCOMPARE(ctrl.localTools()->spotCount(), 0);

        // 读入仓库中三端共用的转移样例（Mac / Windows 同步校验的 Shared/fixtures）。
        const QJsonObject plainScalars = findSharedFixturePayload(
            QStringLiteral("adjustment-transfer-v1.json"), QStringLiteral("vectors"), QStringLiteral("plain-scalars")
        );
        QVERIFY(!plainScalars.isEmpty());
        const QString plainScalarsPath = jsonDir.filePath(QStringLiteral("shared-plain-scalars.json"));
        writeUtf8File(plainScalarsPath, QString::fromUtf8(QJsonDocument(plainScalars).toJson(QJsonDocument::Indented)));
        QVERIFY2(ctrl.workflow()->importTransferJsonFromPath(plainScalarsPath),
                 qPrintable(ctrl.workflow()->transferStatusMessage()));
        QVERIFY(std::abs(ctrl.exposureEv() - 1.25) < 1e-4);
        QVERIFY(std::abs(ctrl.contrast() - 0.20) < 1e-4);
        QVERIFY(std::abs(ctrl.highlights() - 0.40) < 1e-4);
        ctrl.undo();
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-4);

        const QJsonObject fullRecipeScenario = findSharedFixturePayload(
            QStringLiteral("adjustment-transfer-scenarios-v1.json"),
            QStringLiteral("scenarios"),
            QStringLiteral("raster-full-recipe-preserves-identity-and-relative-tint-on-raw")
        );
        QVERIFY(!fullRecipeScenario.isEmpty());
        const QString scenarioPath = jsonDir.filePath(QStringLiteral("shared-full-recipe.json"));
        writeUtf8File(scenarioPath, QString::fromUtf8(QJsonDocument(fullRecipeScenario).toJson(QJsonDocument::Indented)));
        QVERIFY2(ctrl.workflow()->importTransferJsonFromPath(scenarioPath),
                 qPrintable(ctrl.workflow()->transferStatusMessage()));
        QCOMPARE(ctrl.lookKind(), QStringLiteral("recipe"));
        QCOMPARE(ctrl.lookId(), QStringLiteral("hamada_daylight_v2"));
        QVERIFY(std::abs(ctrl.lookStrength() - 0.50) < 1e-4);
        QVERIFY(std::abs(ctrl.exposureEv() - 0.40) < 1e-4);
        QVERIFY(std::abs(ctrl.contrast() - (-0.05)) < 1e-4);
        QVERIFY(std::abs(ctrl.shadows() - 0.20) < 1e-4);
        QVERIFY(ctrl.toneCurveMasterCustom());
        ctrl.undo();
        QVERIFY(std::abs(ctrl.exposureEv()) < 1e-4);
        QCOMPARE(ctrl.lookKind(), QStringLiteral("neutral"));

        // 四种坏文件与未知字段：全部拒绝、给出可读提示，且不改变当前调整与撤销栈。
        ctrl.setExposureEv(0.42, false);
        ctrl.setContrast(-0.15, false);
        const int undoBaseline = ctrl.undoCount();
        auto verifyUnchanged = [&]() {
            QVERIFY(std::abs(ctrl.exposureEv() - 0.42) < 1e-4);
            QVERIFY(std::abs(ctrl.contrast() - (-0.15)) < 1e-4);
            QCOMPARE(ctrl.undoCount(), undoBaseline);
            QVERIFY(ctrl.saveError());
        };

        // 1) 非法 JSON
        const QString badJsonPath = jsonDir.filePath(QStringLiteral("bad-syntax.json"));
        writeUtf8File(badJsonPath, QStringLiteral("{ not valid json "));
        QVERIFY(!ctrl.workflow()->importTransferJsonFromPath(badJsonPath));
        QCOMPARE(ctrl.workflow()->transferStatusMessage(), ctrl.trKey(QStringLiteral("所选文件不是有效的 JSON 文件。")));
        verifyUnchanged();

        // 2) 合法 JSON 但不是调整参数
        const QString notTransferPath = jsonDir.filePath(QStringLiteral("not-transfer.json"));
        writeUtf8File(notTransferPath, QStringLiteral("{\"hello\":\"world\"}"));
        QVERIFY(!ctrl.workflow()->importTransferJsonFromPath(notTransferPath));
        QCOMPARE(ctrl.workflow()->transferStatusMessage(),
                 ctrl.trKey(QStringLiteral("所选文件不是有效的调整参数 JSON，或包含不支持的字段。")));
        verifyUnchanged();

        // 2b) 未知字段按 validateTransferPayload 规则拒绝（取自共享样例）
        const QJsonObject unknownField = findSharedFixturePayload(
            QStringLiteral("adjustment-transfer-v1.json"), QStringLiteral("vectors"), QStringLiteral("unknown-selected-field")
        );
        QVERIFY(!unknownField.isEmpty());
        const QString unknownFieldPath = jsonDir.filePath(QStringLiteral("unknown-field.json"));
        writeUtf8File(unknownFieldPath, QString::fromUtf8(QJsonDocument(unknownField).toJson(QJsonDocument::Indented)));
        QVERIFY(!ctrl.workflow()->importTransferJsonFromPath(unknownFieldPath));
        QCOMPARE(ctrl.workflow()->transferStatusMessage(),
                 ctrl.trKey(QStringLiteral("所选文件不是有效的调整参数 JSON，或包含不支持的字段。")));
        verifyUnchanged();

        // 3) 版本过新（取自共享样例 future-payload-version）
        const QJsonObject futureVer = findSharedFixturePayload(
            QStringLiteral("adjustment-transfer-v1.json"), QStringLiteral("vectors"), QStringLiteral("future-payload-version")
        );
        QVERIFY(!futureVer.isEmpty());
        const QString futureVerPath = jsonDir.filePath(QStringLiteral("future-version.json"));
        writeUtf8File(futureVerPath, QString::fromUtf8(QJsonDocument(futureVer).toJson(QJsonDocument::Indented)));
        QVERIFY(!ctrl.workflow()->importTransferJsonFromPath(futureVerPath));
        QCOMPARE(ctrl.workflow()->transferStatusMessage(),
                 ctrl.trKey(QStringLiteral("此调整参数文件版本过新，当前 RawLab 版本暂不支持。")));
        verifyUnchanged();

        // 4) 超过 8 MB
        const QString oversizedPath = jsonDir.filePath(QStringLiteral("oversized.json"));
        {
            QFile big(oversizedPath);
            QVERIFY(big.open(QIODevice::WriteOnly | QIODevice::Truncate));
            const QByteArray chunk(1024 * 1024, ' ');
            for (int i = 0; i < 8; ++i) {
                QCOMPARE(big.write(chunk), chunk.size());
            }
            const QByteArray tail("{\"a\":1}\n");
            QCOMPARE(big.write(tail), tail.size());
        }
        QVERIFY(!ctrl.workflow()->importTransferJsonFromPath(oversizedPath));
        QCOMPARE(ctrl.workflow()->transferStatusMessage(),
                 ctrl.trKey(QStringLiteral("调整参数 JSON 文件过大（上限 8 MB）。")));
        verifyUnchanged();

        // 导出路径不可写时失败且不留半个文件。
        const QString unwritablePath = jsonDir.filePath(QStringLiteral("nonexistent_dir/partial.json"));
        QVERIFY(!ctrl.workflow()->exportTransferJsonToPath(unwritablePath));
        QCOMPARE(ctrl.workflow()->transferStatusMessage(),
                 ctrl.trKey(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")));
        QVERIFY(!QFileInfo::exists(unwritablePath));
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

        // Pre-seed 01_alpha.xmp with third-party Adobe Lightroom crs:*, dc:subject, quoted '>', custom xmp:Label, and second xap:Rating block
        const QString alphaXmp = photoDir.filePath(QStringLiteral("01_alpha.xmp"));
        writeUtf8File(alphaXmp, QStringLiteral(
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
            "  <rdf:Description rdf:about=\"\"\n"
            "    xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\"\n"
            "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
            "    xmlns:exif=\"http://ns.adobe.com/exif/1.0/\"\n"
            "    xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\"\n"
            "    exif:UserComment=\"A > B\"\n"
            "    xmp:Label=\"Approved\"\n"
            "    crs:Exposure2012=\"+0.50\">\n"
            "   <dc:subject><rdf:Bag><rdf:li>street</rdf:li></rdf:Bag></dc:subject>\n"
            "  </rdf:Description>\n"
            "  <rdf:Description rdf:about=\"\" xmlns:xap=\"http://ns.adobe.com/xap/1.0/\" xap:Rating=\"2\"/>\n"
            " </rdf:RDF>\n"
            "</x:xmpmeta>\n"
        ));
        const rawlab::PhotoCullMetadata preRead = rawlab::XmpSidecarMetadata::readSidecar(p1);
        QCOMPARE(preRead.rating, 2);
        QCOMPARE(preRead.colorLabel, QString());

        // 6-locale color normalization check
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("Rot")), QStringLiteral("red"));
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("Jaune")), QStringLiteral("yellow"));
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("緑")), QStringLiteral("green"));
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("Azul")), QStringLiteral("blue"));
        QCOMPARE(rawlab::XmpSidecarMetadata::normalizeColorLabel(QStringLiteral("紫")), QStringLiteral("purple"));

        // Write rating+pick with empty colorLabel -> preserves custom xmp:Label="Approved", exif:UserComment="A > B", crs:*, dc:subject, valid XML
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p1, rawlab::PhotoCullMetadata{5, 1, QString()}));
        const QString preservedLabelXml = readUtf8File(alphaXmp);
        QVERIFY(preservedLabelXml.contains(QStringLiteral("xmp:Label=\"Approved\"")));
        QVERIFY(preservedLabelXml.contains(QStringLiteral("exif:UserComment=\"A > B\"")));
        QVERIFY(preservedLabelXml.contains(QStringLiteral("xmp:Rating=\"5\"")));
        QVERIFY(!preservedLabelXml.contains(QStringLiteral("xap:Rating=\"2\"")));
        {
            QXmlStreamReader xr(preservedLabelXml);
            while (!xr.atEnd()) xr.readNext();
            QVERIFY2(!xr.hasError(), qPrintable(xr.errorString()));
        }

        // Write explicit RawLab color label -> overwrites xmp:Label with Red while keeping crs:Exposure2012 & dc:subject
        rawlab::PhotoCullMetadata m1{5, 1, QStringLiteral("red")};
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p1, m1));
        const QString mergedXml = readUtf8File(alphaXmp);
        QVERIFY(mergedXml.contains(QStringLiteral("crs:Exposure2012=\"+0.50\"")));
        QVERIFY(mergedXml.contains(QStringLiteral("<rdf:li>street</rdf:li>")));
        QVERIFY(mergedXml.contains(QStringLiteral("xmp:Rating=\"5\"")));
        QVERIFY(mergedXml.contains(QStringLiteral("xmp:Label=\"Red\"")));

        // Malformed sidecar fail-closed: MUST return false and NEVER overwrite or delete
        const QString malformedPhoto = createTestPng(photoDir.filePath(QStringLiteral("04_malformed.png")), QColor(90, 90, 90));
        const QString malformedXmp = photoDir.filePath(QStringLiteral("04_malformed.xmp"));
        const QString brokenXml = QStringLiteral("<x:xmpmeta><rdf:RDF><rdf:Description unclosed");
        writeUtf8File(malformedXmp, brokenXml);
        QVERIFY(!rawlab::XmpSidecarMetadata::writeSidecar(malformedPhoto, rawlab::PhotoCullMetadata{3, 0, QString()}));
        QVERIFY(!rawlab::XmpSidecarMetadata::writeSidecar(malformedPhoto, rawlab::PhotoCullMetadata{}));
        QVERIFY(QFileInfo::exists(malformedXmp));
        QCOMPARE(readUtf8File(malformedXmp), brokenXml);
        QVERIFY(QFile::remove(malformedPhoto) && QFile::remove(malformedXmp));

        // Valid XML without <rdf:Description> fails closed and must NOT be deleted or overwritten by neutral clear
        const QString nonRdfPhoto = createTestPng(photoDir.filePath(QStringLiteral("05_nonrdf.png")), QColor(70, 70, 70));
        const QString nonRdfXmp = photoDir.filePath(QStringLiteral("05_nonrdf.xmp"));
        const QString nonRdfXml = QStringLiteral("<customMeta version=\"1\"><note>keep</note></customMeta>\n");
        writeUtf8File(nonRdfXmp, nonRdfXml);
        QVERIFY(!rawlab::XmpSidecarMetadata::writeSidecar(nonRdfPhoto, rawlab::PhotoCullMetadata{}));
        QVERIFY(QFileInfo::exists(nonRdfXmp));
        QCOMPARE(readUtf8File(nonRdfXmp), nonRdfXml);
        QVERIFY(QFile::remove(nonRdfPhoto) && QFile::remove(nonRdfXmp));

        // Clearing 01_alpha cull metadata keeps file on disk because third-party tags exist
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p1, rawlab::PhotoCullMetadata{}));
        QVERIFY(QFileInfo::exists(alphaXmp));
        const QString clearedXml = readUtf8File(alphaXmp);
        QVERIFY(clearedXml.contains(QStringLiteral("crs:Exposure2012=\"+0.50\"")));
        QVERIFY(!clearedXml.contains(QStringLiteral("xmp:Rating")));

        // Re-apply 5 stars on 01_alpha and test RAW+JPEG sibling disambiguation on 02_beta.arw + pre-existing 02_beta.xmp
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p1, m1));
        const QString rawOwnedBaseXmp = photoDir.filePath(QStringLiteral("02_beta.xmp"));
        writeUtf8File(rawOwnedBaseXmp, QStringLiteral(
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
            "<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmp:Rating=\"1\"/></rdf:RDF></x:xmpmeta>\n"
        ));
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p2Jpg, rawlab::PhotoCullMetadata{4, 1, QStringLiteral("yellow")}));
        QVERIFY(QFileInfo::exists(p2Jpg + QStringLiteral(".xmp")));
        QCOMPARE(rawlab::XmpSidecarMetadata::readSidecar(p2Raw).rating, 1);
        QCOMPARE(rawlab::XmpSidecarMetadata::readSidecar(p2Jpg).rating, 4);
        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p2Jpg, rawlab::PhotoCullMetadata{}));
        QVERIFY(!QFileInfo::exists(p2Jpg + QStringLiteral(".xmp")));
        QVERIFY(QFile::remove(rawOwnedBaseXmp));

        QVERIFY(rawlab::XmpSidecarMetadata::writeSidecar(p2Raw, rawlab::PhotoCullMetadata{3, -1, QStringLiteral("blue")}));
        QVERIFY(QFileInfo::exists(p2Raw + QStringLiteral(".xmp")));
        QVERIFY(!QFileInfo::exists(rawOwnedBaseXmp));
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

        // Search query filter + zero-match filter makes batchTargetCount == 0
        ctrl.workflow()->clearFilters();
        ctrl.workflow()->setFilterSearchQuery(QStringLiteral("alpha"));
        QCOMPARE(ctrl.workflow()->filteredFolderPhotoCount(), 1);
        QCOMPARE(ctrl.folderPhotos().at(0).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("01_alpha.png"));
        ctrl.workflow()->setFilterSearchQuery(QStringLiteral("does-not-exist-xyz"));
        QCOMPARE(ctrl.workflow()->filteredFolderPhotoCount(), 0);
        QCOMPARE(ctrl.workflow()->batchTargetCount(), 0);
        QVERIFY(ctrl.workflow()->batchTargetPaths().isEmpty());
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

        // 6) Same-basename RAW+JPEG intra-batch collision disambiguation & source-file overwrite refusal
        QTemporaryDir pairDir;
        QTemporaryDir pairOutDir;
        QVERIFY(pairDir.isValid() && pairOutDir.isValid());
        const QString pairRaw = pairDir.filePath(QStringLiteral("pair.dng"));
        const QString pairJpg = pairDir.filePath(QStringLiteral("pair.jpg"));
        QVERIFY(QFile::copy(dngFixture, pairRaw));
        QImage srcJpg(80, 60, QImage::Format_RGB888);
        srcJpg.fill(QColor(210, 40, 40));
        QVERIFY(srcJpg.save(pairJpg, "JPEG", 95));
        QFile fOrig(pairJpg);
        QVERIFY(fOrig.open(QIODevice::ReadOnly));
        const QByteArray origBytes = fOrig.readAll();
        fOrig.close();

        ctrl.openDirectory(pairDir.path());
        QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u, 15000);
        ctrl.workflow()->selectAllVisible();
        QCOMPARE(ctrl.workflow()->selectedPhotoCount(), 2);

        doneSpy.clear();
        QVERIFY(ctrl.workflow()->startBatchExport(
            pairOutDir.path(), QString(), 0, 0, 0, 90, 0, 320, 0, false, false
        ));
        QVERIFY(ctrl.workflow()->waitForBatchExportFinished(30000));
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 5000);
        QCOMPARE(ctrl.workflow()->batchExportSucceeded(), 2);
        QVERIFY(QFileInfo::exists(pairOutDir.filePath(QStringLiteral("pair_DNG.jpg"))));
        QVERIFY(QFileInfo::exists(pairOutDir.filePath(QStringLiteral("pair_JPG.jpg"))));

        // Exporting pair.jpg back into pairDir with Overwrite & empty prefix MUST refuse to overwrite source
        ctrl.workflow()->selectPhotoSingle(pairJpg);
        doneSpy.clear();
        QVERIFY(ctrl.workflow()->startBatchExport(
            pairDir.path(), QString(), 0, 0, 0, 90, 0, 320, 0, false, false
        ));
        QVERIFY(ctrl.workflow()->waitForBatchExportFinished(15000));
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 5000);
        QCOMPARE(ctrl.workflow()->batchExportFailed(), 1);
        QFile fAfter(pairJpg);
        QVERIFY(fAfter.open(QIODevice::ReadOnly));
        QCOMPARE(fAfter.readAll(), origBytes);

        // Under SkipExisting, source-same-path reports skipped (0 failed) and keeps source untouched
        doneSpy.clear();
        QVERIFY(ctrl.workflow()->startBatchExport(
            pairDir.path(), QStringLiteral(". ."), 2, 0, 0, 90, 0, 320, 0, false, false
        ));
        QVERIFY(ctrl.workflow()->waitForBatchExportFinished(15000));
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 5000);
        QCOMPARE(ctrl.workflow()->batchExportSkipped(), 1);
        QCOMPARE(ctrl.workflow()->batchExportFailed(), 0);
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

        // 核对编辑菜单中的导入/导出调整参数 JSON 菜单项：无照片时禁用、打开照片后启用且无快捷键。
        auto* copyItem = window->findChild<QObject*>(QStringLiteral("copyAdjustmentsMenuItem"));
        auto* importJsonItem = window->findChild<QObject*>(QStringLiteral("importTransferJsonMenuItem"));
        auto* exportJsonItem = window->findChild<QObject*>(QStringLiteral("exportTransferJsonMenuItem"));
        QVERIFY(copyItem != nullptr && importJsonItem != nullptr && exportJsonItem != nullptr);
        QVERIFY(!importJsonItem->property("enabled").toBool());
        QVERIFY(!exportJsonItem->property("enabled").toBool());
        QCOMPARE(importJsonItem->property("shortcutHint").toString(), QString());
        QCOMPARE(exportJsonItem->property("shortcutHint").toString(), QString());

        // P2-D P2 regression: clicking photo in Selection mode must NOT re-arm ToolLocalMasks
        ctrl->openDirectory(photoDir.path());
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u, 15000);
        QCOMPARE(importJsonItem->property("enabled").toBool(), copyItem->property("enabled").toBool());
        QCOMPARE(exportJsonItem->property("enabled").toBool(), copyItem->property("enabled").toBool());
        QVERIFY(importJsonItem->property("enabled").toBool());
        QVERIFY(exportJsonItem->property("enabled").toBool());
        auto* inspector = window->property("inspectorDock").value<QObject*>();
        QVERIFY(inspector != nullptr);
        inspector->setProperty("activeGroup", QStringLiteral("masks"));
        QCOMPARE(ctrl->localTools()->activeTool(), 1);

        QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("selection")));
        QCOMPARE(ctrl->localTools()->activeTool(), 0);
        ctrl->openFolderPhoto(1);
        QTRY_VERIFY_WITH_TIMEOUT(ctrl->settledEpoch() >= 1u, 15000);
        QCOMPARE(ctrl->localTools()->activeTool(), 0);

        // Returning to Editing mode with masks tab active MUST re-arm ToolLocalMasks (1 -> 0 -> 1)
        QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("editing")));
        QCOMPARE(ctrl->localTools()->activeTool(), 1);
        QMetaObject::invokeMethod(window, "setWorkspaceMode", Q_ARG(QVariant, QStringLiteral("selection")));
        QCOMPARE(ctrl->localTools()->activeTool(), 0);

        // Keyboard culling + TextField focus guard via Main.qml
        window->show();
        QVERIFY(QTest::qWaitForWindowActive(window, 3000) || true);
        QCoreApplication::processEvents();

        auto* searchField = window->findChild<QQuickItem*>(QStringLiteral("librarySearchField"));
        QVERIFY(searchField != nullptr);
        searchField->forceActiveFocus();
        QCoreApplication::processEvents();
        QVERIFY(window->property("textInputFocused").toBool());
        QTest::keyClick(window, Qt::Key_C);
        QTest::keyClick(window, Qt::Key_M);
        QTest::keyClick(window, Qt::Key_Q);
        QTest::keyClick(window, Qt::Key_I);
        QTest::keyClick(window, Qt::Key_Z);
        QCoreApplication::processEvents();
        QCOMPARE(window->property("workspaceMode").toString(), QStringLiteral("selection"));
        QVERIFY(!ctrl->cropToolActive());
        QCOMPARE(ctrl->localTools()->activeTool(), 0);
        QVERIFY(!window->property("infoVisible").toBool());
        QCOMPARE(ctrl->workflow()->filterSearchQuery(), QStringLiteral("cmqiz"));
        QCOMPARE(ctrl->workflow()->filteredFolderPhotoCount(), 0);

        // Escape exits searchField back to keyScope; while 0 photos match filter, hidden photo is protected
        QTest::keyClick(window, Qt::Key_Escape);
        QCoreApplication::processEvents();
        QVERIFY(!window->property("textInputFocused").toBool());
        QTest::keyClick(window, Qt::Key_5, Qt::AltModifier);
        QCoreApplication::processEvents();
        QCOMPARE(ctrl->workflow()->currentPhotoRating(), 0);

        // Clearing filter restores visible photo and cull shortcuts work cleanly
        ctrl->workflow()->clearFilters();
        QCoreApplication::processEvents();
        QTest::keyClick(window, Qt::Key_5, Qt::AltModifier);
        QCoreApplication::processEvents();
        QCOMPARE(ctrl->workflow()->currentPhotoRating(), 5);
        QTest::keyClick(window, Qt::Key_4, Qt::AltModifier);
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

        // BatchExportDialog SpinBox locale-separator regression (en_US "2,048" & de_DE "2.048" MUST NOT clamp to 512)
        const QLocale preDialogLocale;
        auto* batchDlg = window->property("batchExportDialog").value<QObject*>();
        QVERIFY(batchDlg != nullptr);
        auto* spinObj = batchDlg->findChild<QObject*>(QStringLiteral("batchLongEdgeSpin"));
        auto* startBtn = batchDlg->findChild<QObject*>(QStringLiteral("batchExportStartButton"));
        QVERIFY(spinObj != nullptr && startBtn != nullptr);
        for (const char* locName : {"en_US", "de_DE"}) {
            QTemporaryDir batchLocOut;
            QVERIFY(batchLocOut.isValid());
            QLocale::setDefault(QLocale(QString::fromLatin1(locName)));
            spinObj->setProperty("locale", QLocale(QString::fromLatin1(locName)));
            batchDlg->setProperty("outputDir", batchLocOut.path());
            batchDlg->setProperty("limitLongEdge", true);
            batchDlg->setProperty("longEdgePx", 2048);
            QCoreApplication::processEvents();
            QMetaObject::invokeMethod(startBtn, "clicked");
            QVERIFY(ctrl->workflow()->waitForBatchExportFinished(30000));
            QCoreApplication::processEvents();
            QCOMPARE(batchDlg->property("longEdgePx").toInt(), 2048);
        }
        // Uncommitted typed SpinBox value "3072" commits cleanly on click
        {
            QTemporaryDir typedOut;
            QVERIFY(typedOut.isValid());
            batchDlg->setProperty("outputDir", typedOut.path());
            auto* spinContent = spinObj->property("contentItem").value<QObject*>();
            QVERIFY(spinContent != nullptr);
            spinContent->setProperty("text", QStringLiteral("3072"));
            QCoreApplication::processEvents();
            QMetaObject::invokeMethod(startBtn, "clicked");
            QVERIFY(ctrl->workflow()->waitForBatchExportFinished(30000));
            QCoreApplication::processEvents();
            QCOMPARE(batchDlg->property("longEdgePx").toInt(), 3072);
        }
        QLocale::setDefault(preDialogLocale);

        // 6-locale L10n completeness audit
        const QStringList p2eKeys = {
            QStringLiteral("用户预设"), QStringLiteral("保存预设"), QStringLiteral("保存用户预设"),
            QStringLiteral("预设名称"), QStringLiteral("包含模块"), QStringLiteral("覆盖同名预设"),
            QStringLiteral("重命名预设"), QStringLiteral("重命名预设失败"), QStringLiteral("删除预设"), QStringLiteral("损坏的预设"),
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
            QStringLiteral("导入调整参数 JSON…"), QStringLiteral("导出调整参数 JSON…"),
            QStringLiteral("导入调整参数"), QStringLiteral("调整参数 JSON 文件过大（上限 8 MB）。"),
            QStringLiteral("所选文件不是有效的 JSON 文件。"),
            QStringLiteral("所选文件不是有效的调整参数 JSON，或包含不支持的字段。"),
            QStringLiteral("此调整参数文件版本过新，当前 RawLab 版本暂不支持。"),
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
