#include "../Bridge/CatalogModels.h"
#include "../Bridge/DevelopController.h"
#include "../Bridge/EditStoreBridge.h"
#include "../Viewport/HistogramItem.h"
#include "analog_extension.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <QProcess>

#include <cmath>
#include <cstring>
#include <limits.h>
#include <string>
#include <sys/stat.h>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

namespace {

QString fixturePath(const QString& name) {
    return QDir(QStringLiteral(RAWLAB_SOURCE_ROOT))
        .filePath(QStringLiteral("lutools/tests/fixtures/%1").arg(name));
}

QJsonObject buildPosixIdentity(const QString& filePath) {
    char resolved[PATH_MAX];
    const QByteArray utf8 = filePath.toUtf8();
    const char* canonical = ::realpath(utf8.constData(), resolved);
    struct stat st {};
    ::stat(canonical != nullptr ? canonical : utf8.constData(), &st);
    const double modCf = static_cast<double>(static_cast<int64_t>(st.st_mtim.tv_sec) - 978307200LL) +
                         (static_cast<double>(st.st_mtim.tv_nsec) / 1e9);
    QJsonObject obj;
    obj.insert(QStringLiteral("fileNumber"), static_cast<qint64>(st.st_ino));
    obj.insert(QStringLiteral("modified"), modCf);
    obj.insert(QStringLiteral("path"), QString::fromUtf8(canonical != nullptr ? canonical : utf8.constData()));
    obj.insert(QStringLiteral("size"), static_cast<qint64>(st.st_size));
    return obj;
}

double weightedHistogramMean(const std::array<uint32_t, 768>& bins) {
    double weighted = 0.0;
    double total = 0.0;
    for (int ch = 0; ch < 3; ++ch) {
        const size_t offset = static_cast<size_t>(ch) * 256u;
        for (int b = 0; b < 256; ++b) {
            const double count = static_cast<double>(bins[offset + static_cast<size_t>(b)]);
            weighted += count * static_cast<double>(b);
            total += count;
        }
    }
    return total > 0.0 ? (weighted / total) : 0.0;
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

struct MockAnalogState {
    int diffusionCalls = 0;
    int filmCalls = 0;
    std::string lastDiffusionJson;
    std::string lastFilmJson;
};

int32_t mockAnalogQueryCatalog(void* /*ctx*/, char** outJson) {
    const char* catalog =
        "{\"diffusion\":[{\"family\":\"Shadow-Retaining Mist\",\"preset\":\"Light 1/4\",\"scales\":3,\"tier\":\"pro\"}],"
        "\"stocks\":[{\"name\":\"Portra 160\",\"system\":\"C-41\",\"default_print\":\"auto\"}],"
        "\"prints\":[\"auto\",\"Kodak 2383\"],\"formats\":[\"35mm\",\"120\"]}";
    const size_t n = std::strlen(catalog);
    *outJson = static_cast<char*>(std::malloc(n + 1u));
    std::memcpy(*outJson, catalog, n + 1u);
    return RAWLAB_ANALOG_OK;
}

void mockAnalogFree(char* ptr) {
    std::free(ptr);
}

int32_t mockAnalogReady(void* /*ctx*/) {
    return 1;
}

int32_t mockAnalogHalo(void* /*ctx*/, const rawlab_analog_halo_query_v1* /*q*/, int32_t* outHalo) {
    *outHalo = 0;
    return RAWLAB_ANALOG_OK;
}

int32_t mockRunDiffusionCpu(
    void* ctx,
    const rawlab_analog_linear_view_v1* image,
    const rawlab_analog_diffusion_exec_v1* exec
) {
    auto* st = static_cast<MockAnalogState*>(ctx);
    st->diffusionCalls += 1;
    if (exec != nullptr && exec->params_json != nullptr) {
        st->lastDiffusionJson = exec->params_json;
    }
    if (image != nullptr && image->rgb != nullptr && image->width > 0 && image->height > 0) {
        const size_t n = static_cast<size_t>(image->width) * static_cast<size_t>(image->height) * 3u;
        for (size_t i = 0; i < n; ++i) {
            image->rgb[i] = image->rgb[i] * 1.04f;
        }
    }
    return RAWLAB_ANALOG_OK;
}

int32_t mockRunFilmCpu(
    void* ctx,
    const rawlab_analog_linear_view_v1* linearIn,
    const rawlab_analog_linear_view_v1* displayOut,
    const rawlab_analog_film_exec_v1* exec
) {
    auto* st = static_cast<MockAnalogState*>(ctx);
    st->filmCalls += 1;
    if (exec != nullptr && exec->params_json != nullptr) {
        st->lastFilmJson = exec->params_json;
    }
    if (linearIn != nullptr && displayOut != nullptr && linearIn->rgb != nullptr && displayOut->rgb != nullptr) {
        const size_t pixels = static_cast<size_t>(linearIn->width) * static_cast<size_t>(linearIn->height);
        for (size_t i = 0; i < pixels; ++i) {
            const float r = std::clamp(linearIn->rgb[i * 3u] * 0.92f + 0.04f, 0.0f, 1.0f);
            const float g = std::clamp(linearIn->rgb[i * 3u + 1u] * 0.88f + 0.03f, 0.0f, 1.0f);
            const float b = std::clamp(linearIn->rgb[i * 3u + 2u] * 0.82f + 0.02f, 0.0f, 1.0f);
            displayOut->rgb[i * 3u] = r;
            displayOut->rgb[i * 3u + 1u] = g;
            displayOut->rgb[i * 3u + 2u] = b;
        }
    }
    return RAWLAB_ANALOG_OK;
}

struct ScopedAnalogUnregister {
    ~ScopedAnalogUnregister() { sony2fuji_unregister_analog_extension(); }
};

bool hasTiff16BitsPerSample(const QByteArray& bytes) {
    if (bytes.size() < 16) return false;
    const bool le = (bytes[0] == 'I' && bytes[1] == 'I');
    const bool be = (bytes[0] == 'M' && bytes[1] == 'M');
    if (!le && !be) return false;
    auto readU16 = [&](int off) -> uint16_t {
        const auto b0 = static_cast<uint8_t>(bytes[off]);
        const auto b1 = static_cast<uint8_t>(bytes[off + 1]);
        return le ? static_cast<uint16_t>(b0 | (b1 << 8)) : static_cast<uint16_t>((b0 << 8) | b1);
    };
    auto readU32 = [&](int off) -> uint32_t {
        const auto b0 = static_cast<uint8_t>(bytes[off]);
        const auto b1 = static_cast<uint8_t>(bytes[off + 1]);
        const auto b2 = static_cast<uint8_t>(bytes[off + 2]);
        const auto b3 = static_cast<uint8_t>(bytes[off + 3]);
        return le
            ? (uint32_t(b0) | (uint32_t(b1) << 8) | (uint32_t(b2) << 16) | (uint32_t(b3) << 24))
            : ((uint32_t(b0) << 24) | (uint32_t(b1) << 16) | (uint32_t(b2) << 8) | uint32_t(b3));
    };
    if (readU16(2) != 42u) return false;
    const uint32_t ifdOffset = readU32(4);
    if (ifdOffset + 2u > static_cast<uint32_t>(bytes.size())) return false;
    const uint16_t count = readU16(static_cast<int>(ifdOffset));
    for (uint16_t i = 0; i < count; ++i) {
        const uint32_t entryOff = ifdOffset + 2u + static_cast<uint32_t>(i) * 12u;
        if (entryOff + 12u > static_cast<uint32_t>(bytes.size())) break;
        const uint16_t tag = readU16(static_cast<int>(entryOff));
        if (tag == 258u) {  // BitsPerSample
            const uint32_t valCount = readU32(static_cast<int>(entryOff + 4u));
            const uint32_t valOrOff = readU32(static_cast<int>(entryOff + 8u));
            if (valCount == 1u) {
                return readU16(static_cast<int>(entryOff + 8u)) == 16u;
            }
            if (valOrOff + 6u <= static_cast<uint32_t>(bytes.size())) {
                return readU16(static_cast<int>(valOrOff)) == 16u &&
                       readU16(static_cast<int>(valOrOff + 2u)) == 16u &&
                       readU16(static_cast<int>(valOrOff + 4u)) == 16u;
            }
        }
    }
    return false;
}

}  // namespace

class DarkroomExportTests : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> testDataDir_;

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
        qputenv("RAWLAB_ASSETS_ROOT", QByteArray(RAWLAB_SOURCE_ROOT));
    }

    void init() {
        testDataDir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(testDataDir_->isValid());
        qputenv("RAWLAB_DATA_DIR", testDataDir_->path().toUtf8());
    }

    void cleanupTestCase() {
        qunsetenv("RAWLAB_DATA_DIR");
        testDataDir_.reset();
    }

    void editsJsonReadModifyMergePreservesUnknownFields() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = QDir(tempDir.path()).filePath(QStringLiteral("xdg-data"));
        const QString editsDir = QDir(dataDir).filePath(QStringLiteral("Edits"));
        QVERIFY(QDir().mkpath(editsDir));

        const QString srcDng = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        QVERIFY(QFile::exists(srcDng));
        const QString photoPath = QDir(tempDir.path()).filePath(QStringLiteral("sample_preserve.dng"));
        QVERIFY(QFile::copy(srcDng, photoPath));

        const QJsonObject idObj = buildPosixIdentity(photoPath);
        const QString canonicalKey = idObj.value(QStringLiteral("path")).toString();

        // Seed edits.json with unknown root keys, sibling photo record, unknown wrapper, unknown state, and orthogonal settings.
        QJsonObject settings;
        settings.insert(QStringLiteral("processing"), QJsonObject{{QStringLiteral("family"), QStringLiteral("rawlab")}, {QStringLiteral("quality"), QStringLiteral("standard")}, {QStringLiteral("version"), 4}});
        settings.insert(QStringLiteral("exposure"), 0.35);
        settings.insert(QStringLiteral("futureSplineV99"), QJsonArray{0.1, 0.5, 0.9});
        settings.insert(QStringLiteral("cameraCalibration"), QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("enabled"), true}});

        QJsonObject stateObj;
        stateObj.insert(QStringLiteral("filmID"), QString());
        stateObj.insert(QStringLiteral("masterRecipeID"), QJsonValue::Null);
        stateObj.insert(QStringLiteral("futureStateTag"), 42);
        stateObj.insert(QStringLiteral("settings"), settings);

        QJsonObject targetRec;
        targetRec.insert(QStringLiteral("identity"), idObj);
        targetRec.insert(QStringLiteral("state"), stateObj);
        targetRec.insert(QStringLiteral("wrapperExtra"), QStringLiteral("keep-wrapper"));

        QJsonObject siblingRec;
        siblingRec.insert(QStringLiteral("identity"), QJsonObject{{QStringLiteral("path"), QStringLiteral("/tmp/untouched-sibling.arw")}});
        siblingRec.insert(QStringLiteral("state"), QJsonObject{{QStringLiteral("filmID"), QString()}, {QStringLiteral("settings"), QJsonObject{{QStringLiteral("exposure"), 1.25}}}});

        QJsonObject records;
        records.insert(canonicalKey, targetRec);
        records.insert(QStringLiteral("/tmp/untouched-sibling.arw"), siblingRec);

        QJsonObject rootJson;
        rootJson.insert(QStringLiteral("version"), 1);
        rootJson.insert(QStringLiteral("customRootMeta"), QJsonObject{{QStringLiteral("versionTag"), QStringLiteral("future-99")}, {QStringLiteral("keep"), true}});
        rootJson.insert(QStringLiteral("records"), records);

        const QString editsJsonPath = QDir(editsDir).filePath(QStringLiteral("edits.json"));
        {
            QFile f(editsJsonPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(rootJson).toJson(QJsonDocument::Indented));
        }

        // Open photo in DevelopController -> must load existing 0.35 EV.
        rawlab::DevelopController controller;
        controller.setDataDir(dataDir);
        controller.setPreviewLongEdge(128);
        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        controller.openFile(photoPath);
        QVERIFY(std::abs(controller.exposureEv() - 0.35) < 1e-5);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));

        // Modify P1-F parameters and save.
        controller.setExposureEv(0.85, false);
        controller.setSCurve(0.25, false);
        controller.setWhitePoint(0.15, false);
        controller.setBlackPoint(-0.10, false);
        controller.setVibrance(0.20, false);
        controller.setWbTempKelvin(5400.0, false);
        controller.setWbTint(8.0, false);
        if (controller.lutAssetsAvailable()) {
            controller.applyBundledLook(QStringLiteral("RawLab_look_portra_400_sRGB_v1"));
            controller.setLookStrength(0.80, false);
        }
        QVERIFY(controller.flushPendingSave());
        QVERIFY(controller.worker().waitForIdle(5000));

        // Re-open in a brand new controller -> verify full persistence round-trip.
        rawlab::DevelopController reloadController;
        reloadController.setDataDir(dataDir);
        reloadController.setPreviewLongEdge(128);
        reloadController.openFile(photoPath);
        QVERIFY(std::abs(reloadController.exposureEv() - 0.85) < 1e-4);
        QVERIFY(std::abs(reloadController.sCurve() - 0.25) < 1e-4);
        QVERIFY(std::abs(reloadController.whitePoint() - 0.15) < 1e-4);
        QVERIFY(std::abs(reloadController.blackPoint() - (-0.10)) < 1e-4);
        QVERIFY(std::abs(reloadController.vibrance() - 0.20) < 1e-4);
        QCOMPARE(reloadController.wbMode(), static_cast<int>(SONY2FUJI_WB_TEMPERATURE));
        QVERIFY(std::abs(reloadController.wbTempKelvin() - 5400.0) < 1e-2);
        QVERIFY(std::abs(reloadController.wbTint() - 8.0) < 1e-2);
        if (reloadController.lutAssetsAvailable()) {
            QCOMPARE(reloadController.lookKind(), QStringLiteral("builtin"));
            QCOMPARE(reloadController.lookId(), QStringLiteral("RawLab_look_portra_400_sRGB_v1"));
            QVERIFY(std::abs(reloadController.lookStrength() - 0.80) < 1e-4);
        }
        QVERIFY(reloadController.worker().waitForIdle(5000));

        // Verify edits.db retained ALL unknown/orthogonal fields intact (Linux no longer mirrors edits.json)!
        {
            sony2fuji_store* nativeStore = nullptr;
            QCOMPARE(sony2fuji_store_open(dataDir.toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &nativeStore), SONY2FUJI_STATUS_OK);
            sony2fuji_blob snapBlob{};
            QCOMPARE(sony2fuji_edits_export_snapshot(nativeStore, &snapBlob), SONY2FUJI_STATUS_OK);
            const QJsonObject snapObj = QJsonDocument::fromJson(
                QByteArray(static_cast<const char*>(snapBlob.data), static_cast<qsizetype>(snapBlob.size_bytes))
            ).object();
            sony2fuji_release_blob(&snapBlob);
            sony2fuji_store_close(nativeStore);

            QCOMPARE(snapObj.value(QStringLiteral("root_unknown")).toObject()
                         .value(QStringLiteral("customRootMeta")).toObject()
                         .value(QStringLiteral("versionTag")).toString(),
                     QStringLiteral("future-99"));
            const QJsonObject afterRecords = snapObj.value(QStringLiteral("records")).toObject();
            QVERIFY(afterRecords.contains(QStringLiteral("/tmp/untouched-sibling.arw")));
            const QJsonObject afterTarget = afterRecords.value(canonicalKey).toObject();
            const QJsonObject afterUnk = afterTarget.value(QStringLiteral("unknown_slices")).toObject();
            QCOMPARE(afterUnk.value(QStringLiteral("record_wrapperExtra")).toString(), QStringLiteral("keep-wrapper"));
            QCOMPARE(afterUnk.value(QStringLiteral("record")).toObject().value(QStringLiteral("futureStateTag")).toInt(), 42);
            QCOMPARE(afterUnk.value(QStringLiteral("settings")).toObject().value(QStringLiteral("futureSplineV99")).toArray().size(), 3);
            const QJsonObject afterSettings = afterTarget.value(QStringLiteral("state")).toObject().value(QStringLiteral("settings")).toObject();
            QVERIFY(afterSettings.value(QStringLiteral("cameraCalibration")).isObject());
            QVERIFY(std::abs(afterSettings.value(QStringLiteral("exposure")).toDouble() - 0.85) < 1e-4);
        }

        // Resetting P1-F adjustments must NOT delete the record when orthogonal/unknown fields exist.
        reloadController.resetAdjustments();
        QVERIFY(reloadController.worker().waitForIdle(5000));
        {
            sony2fuji_store* nativeStore = nullptr;
            QCOMPARE(sony2fuji_store_open(dataDir.toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &nativeStore), SONY2FUJI_STATUS_OK);
            int32_t found = 0;
            sony2fuji_blob blob{};
            QCOMPARE(sony2fuji_edits_get(nativeStore, canonicalKey.toUtf8().constData(), 0, &found, &blob), SONY2FUJI_STATUS_OK);
            QCOMPARE(found, 1);
            const QJsonObject resetRec = QJsonDocument::fromJson(
                QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
            ).object();
            sony2fuji_release_blob(&blob);
            sony2fuji_store_close(nativeStore);
            QCOMPARE(resetRec.value(QStringLiteral("unknown_slices")).toObject()
                         .value(QStringLiteral("record_wrapperExtra")).toString(),
                     QStringLiteral("keep-wrapper"));
            QVERIFY(resetRec.value(QStringLiteral("unknown_slices")).toObject()
                        .value(QStringLiteral("settings")).toObject()
                        .contains(QStringLiteral("futureSplineV99")));
        }
    }

    // exFAT/FAT 存储卡重新插上后文件号会变，照片没换，编辑不能丢；修改时间变了才算换过。
    void editsSurviveANewFileNumber() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QDir dir(tempDir.path());
        const QString photo = dir.filePath(QStringLiteral("card.dng")), copy = dir.filePath(QStringLiteral("copy"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photo));
        const auto openAndReadExposure = [&](double change) {
            rawlab::DevelopController controller;
            controller.setDataDir(dir.filePath(QStringLiteral("xdg-data")));
            controller.setPreviewLongEdge(128);
            controller.openFile(photo);
            if (change != 0.0) controller.setExposureEv(change, false);
            return controller.flushPendingSave() && controller.worker().waitForIdle(15000) ? controller.exposureEv() : -99.0;
        };
        QVERIFY(std::abs(openAndReadExposure(0.85) - 0.85) < 1e-5);

        const auto setModified = [](const QString& path, const QDateTime& time) {
            QFile file(path);
            return file.open(QIODevice::ReadWrite) && file.setFileTime(time, QFileDevice::FileModificationTime);
        };
        const QDateTime modified = QFileInfo(photo).lastModified();
        const QJsonValue oldNumber = buildPosixIdentity(photo).value(QStringLiteral("fileNumber"));
        QVERIFY(QFile::copy(photo, copy) && setModified(copy, modified));
        QVERIFY(QFile::remove(photo) && QFile::rename(copy, photo));
        QVERIFY(buildPosixIdentity(photo).value(QStringLiteral("fileNumber")) != oldNumber);
        QVERIFY(std::abs(openAndReadExposure(0.0) - 0.85) < 1e-5);

        QVERIFY(setModified(photo, modified.addSecs(60)));
        QCOMPARE(openAndReadExposure(0.0), 0.0);
    }

    void deterministicLocaleTrKeyWorksAcrossLocales() {
        const QLocale saved = QLocale();
        rawlab::DevelopController controller;

        QLocale::setDefault(QLocale::English);
        QCOMPARE(controller.trKey(QStringLiteral("曝光")), QStringLiteral("Exposure"));
        QCOMPARE(controller.trKey(QStringLiteral("RGB 直方图")), QStringLiteral("RGB Histogram"));
        QCOMPARE(controller.trKey(QStringLiteral("导出照片")), QStringLiteral("Export Photo"));

        QLocale::setDefault(QLocale::Japanese);
        QCOMPARE(controller.trKey(QStringLiteral("导出照片")), QStringLiteral("写真を書き出す"));

        QLocale::setDefault(saved);
    }

    void histogramComputedByCoreShiftsWithExposure() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        rawlab::DevelopController controller;
        controller.setDataDir(tempDir.path());
        controller.setPreviewLongEdge(256);
        rawlab::HistogramItem histItem;
        controller.attachHistogram(&histItem);

        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        controller.openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        QVERIFY(histItem.hasData());

        frameSpy.clear();
        controller.setExposureEv(-2.0, false);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        const auto darkFrame = controller.latestFrame();
        QVERIFY(darkFrame != nullptr && darkFrame->hasHistogram);
        const double darkMean = weightedHistogramMean(darkFrame->rgbBins);

        frameSpy.clear();
        controller.setExposureEv(2.5, false);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        const auto brightFrame = controller.latestFrame();
        QVERIFY(brightFrame != nullptr && brightFrame->hasHistogram);
        const double brightMean = weightedHistogramMean(brightFrame->rgbBins);

        QVERIFY2(
            brightMean > darkMean + 25.0,
            qPrintable(QStringLiteral("Expected bright histogram mean (%1) > dark (%2) + 25").arg(brightMean).arg(darkMean))
        );
    }

    void looksMasterRecipesAndProcessingSettingsRenderCleanly() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        rawlab::DevelopController controller;
        controller.setDataDir(tempDir.path());
        controller.setPreviewLongEdge(256);
        QCOMPARE(controller.bundledLooks().size(), 24);
        QCOMPARE(controller.masterRecipes().size(), 13);
        QCOMPARE(controller.catalog().masterRecipes().size(), size_t(14));

        // Verify Master Recipe names, subtitles, tooltips (summaries), and activeLookTitle localize cleanly
        // under English and non-CJK fallback locales (e.g., Dutch nl_NL -> English), with zero leaked CJK.
        {
            const QLocale previousLocale;
            const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(previousLocale); });
            auto hasCjk = [](const QString& text) {
                for (const QChar ch : text) {
                    if (ch.unicode() >= 0x4E00u && ch.unicode() <= 0x9FFFu) return true;
                }
                return false;
            };
            for (const QLocale& loc : {
                     QLocale(QLocale::English, QLocale::UnitedStates),
                     QLocale(QLocale::Dutch, QLocale::Netherlands)
                 }) {
                QLocale::setDefault(loc);
                const QVariantList localizedRecipes = controller.masterRecipes();
                QCOMPARE(localizedRecipes.size(), 13);
                QString hamadaName;
                QString yasuiName;
                for (const QVariant& item : localizedRecipes) {
                    const QVariantMap row = item.toMap();
                    const QString id = row.value(QStringLiteral("id")).toString();
                    const QString name = row.value(QStringLiteral("name")).toString();
                    const QString subtitle = row.value(QStringLiteral("subtitle")).toString();
                    const QString summary = row.value(QStringLiteral("summary")).toString();
                    QVERIFY2(!name.isEmpty() && !hasCjk(name), qPrintable(id + QStringLiteral(": ") + name));
                    QVERIFY2(!subtitle.isEmpty() && !hasCjk(subtitle), qPrintable(id + QStringLiteral(": ") + subtitle));
                    QVERIFY2(!summary.isEmpty() && !hasCjk(summary), qPrintable(id + QStringLiteral(": ") + summary));
                    if (id == QStringLiteral("hamada_daylight_v2")) hamadaName = name;
                    if (id == QStringLiteral("takashi_yasui_zen")) yasuiName = name;
                }
                QCOMPARE(hamadaName, QStringLiteral("Hideaki Hamada"));
                QCOMPARE(yasuiName, QStringLiteral("Takashi Yasui"));
            }
        }

        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        const QString dng = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        controller.openFile(dng);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        const QImage neutralImg = controller.latestFrame()->image;
        QVERIFY(!neutralImg.isNull());

        // Apply Master Recipe v5 at 100% and 50% strength and validate generated CanonicalEditState JSON.
        frameSpy.clear();
        controller.applyMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        QCOMPARE(controller.lookKind(), QStringLiteral("recipe"));
        QCOMPARE(controller.lookId(), QStringLiteral("hamada_daylight_v2"));
        {
            const QLocale previousLocale;
            const auto restoreLocale = qScopeGuard([&] { QLocale::setDefault(previousLocale); });
            QLocale::setDefault(QLocale(QLocale::Dutch, QLocale::Netherlands));
            QCOMPARE(controller.activeLookTitle(), QStringLiteral("Hideaki Hamada"));
        }
        const std::string recipeJson = rawlab::buildCanonicalEditStateJson(
            controller.darkroomState(), controller.catalog(), false, dng, nullptr
        );
        sony2fuji_session* tmpSession = nullptr;
        QCOMPARE(sony2fuji_session_create(&tmpSession), SONY2FUJI_STATUS_OK);
        QVERIFY(tmpSession != nullptr);
        QCOMPARE(sony2fuji_apply_params_json(tmpSession, recipeJson.c_str()), SONY2FUJI_STATUS_OK);
        QCOMPARE(sony2fuji_session_destroy(tmpSession), SONY2FUJI_STATUS_OK);

        // Also validate a standalone CLI RecipeFile export JSON (schema v24 with output) via sony2fuji_edit_recipe_validate_json.
        rawlab::DarkroomState exportState{};
        exportState.params.exposureEv = 0.5f;
        rawlab::ExportOptions exportOpts{};
        exportOpts.outputPath = QDir(tempDir.path()).filePath(QStringLiteral("validate_only.tif"));
        exportOpts.format = rawlab::ExportOptions::Format::Tiff16;
        exportOpts.colorSpace = static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_DISPLAY_P3);
        const std::string cliRecipeJson = rawlab::buildCanonicalEditStateJson(
            exportState, controller.catalog(), false, dng, &exportOpts
        );
        sony2fuji_blob errBlob{};
        const sony2fuji_status valSt = sony2fuji_edit_recipe_validate_json(cliRecipeJson.c_str(), &errBlob);
        const QString errMsg = (errBlob.data != nullptr && errBlob.size_bytes > 0u)
            ? QString::fromUtf8(static_cast<const char*>(errBlob.data), static_cast<qsizetype>(errBlob.size_bytes))
            : QString();
        sony2fuji_release_blob(&errBlob);
        QVERIFY2(valSt == SONY2FUJI_STATUS_OK, qPrintable(errMsg));

        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        const QImage recipe100 = controller.latestFrame()->image;
        QVERIFY(imageMeanAbsDiff(neutralImg, recipe100) > 3.0);

        frameSpy.clear();
        controller.setLookStrength(0.5, false);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        const QImage recipe50 = controller.latestFrame()->image;
        QVERIFY(imageMeanAbsDiff(recipe100, recipe50) > 1.5);

        // Apply Bundled Look when LUT assets are hydrated.
        if (controller.lutAssetsAvailable()) {
            frameSpy.clear();
            controller.applyBundledLook(QStringLiteral("RawLab_look_2383_sRGB_v1"));
            QCOMPARE(controller.lookKind(), QStringLiteral("builtin"));
            QVERIFY(frameSpy.wait(15000));
            QVERIFY(controller.worker().waitForIdle(5000));
            QVERIFY(imageMeanAbsDiff(neutralImg, controller.latestFrame()->image) > 2.0);
        }

        // Toggle processing v4 -> v3 -> v4 & rawDetail off -> on cleanly.
        controller.setNeutralLook();
        QVERIFY(controller.worker().waitForIdle(5000));
        frameSpy.clear();
        controller.setRawDetail(false);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        QVERIFY(controller.errorMessage().isEmpty());

        frameSpy.clear();
        controller.setProcessingVersion(3);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        QCOMPARE(controller.processingSummaryText(), QStringLiteral("RawLab v3"));
    }

    // 不注册替身，走仓库自带的胶片数据：面板靠 analogAvailable 决定是否出现。
    void bundledFilmDataIsFoundAndChangesTheFrame() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        rawlab::DevelopController controller;
        controller.setDataDir(tempDir.path());
        controller.setPreviewLongEdge(128);
        QVERIFY(controller.analogAvailable());
        const QVariantList stocks = controller.analogCatalog().value(QStringLiteral("stocks")).toList();
        QVERIFY(!stocks.isEmpty());

        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        controller.openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        const auto before = controller.latestFrame();
        QVERIFY(before != nullptr);

        frameSpy.clear();
        controller.updateAnalogFilmEmulsion(
            QVariantMap{
                {QStringLiteral("enabled"), true},
                {QStringLiteral("stock"), stocks.constFirst().toMap().value(QStringLiteral("name"))}
            },
            false
        );
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        QVERIFY2(controller.errorMessage().isEmpty(), qPrintable(controller.errorMessage()));
        const auto after = controller.latestFrame();
        QVERIFY(after != nullptr);
        QVERIFY(before->rgbBins != after->rgbBins);
    }

    // 安装后命令行工具要自己找到胶片数据：<前缀>/bin/sony2fuji 旁边是 <前缀>/Shared/AnalogAssets。
    void installedCliFindsFilmData() {
        QDir coreDir(QStringLiteral(RAWLAB_LUTOOLS_BUILD_DIR));
        QString cli = coreDir.filePath(QStringLiteral("bin/sony2fuji"));
        if (!QFileInfo::exists(cli)) cli = coreDir.filePath(QStringLiteral("sony2fuji"));
        QTemporaryDir tempDir;
        const QDir root(tempDir.path());
        QVERIFY(root.mkpath(QStringLiteral("app/bin")) && root.mkpath(QStringLiteral("app/Shared")));
        const QString installed = root.filePath(QStringLiteral("app/bin/sony2fuji"));
        QVERIFY2(QFile::copy(cli, installed), qPrintable(cli));

        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.remove(QStringLiteral("RAWLAB_ANALOG_ASSETS_DIR"));
        rawlab::AnalogFilmState film{};
        film.enabled = true;
        const auto render = [&](const QString& name) {
            const QString out = root.filePath(name);
            const QJsonObject recipe{
                {QStringLiteral("schema_version"), 28},
                {QStringLiteral("processing"), QJsonObject{{QStringLiteral("family"), QStringLiteral("rawlab")},
                    {QStringLiteral("version"), 4}, {QStringLiteral("quality"), QStringLiteral("standard")}}},
                {QStringLiteral("input"), QJsonObject{{QStringLiteral("type"), QStringLiteral("raw")},
                    {QStringLiteral("path"), fixturePath(QStringLiteral("bayer-demosaic.dng"))}}},
                {QStringLiteral("edits"), QJsonObject{{QStringLiteral("film_emulsion"), film.toJson(false)},
                    {QStringLiteral("exposure"), QJsonObject{{QStringLiteral("mode"), QStringLiteral("preview")}}}}},
                {QStringLiteral("output"), QJsonObject{{QStringLiteral("path"), out},
                    {QStringLiteral("color_space"), QStringLiteral("srgb")}, {QStringLiteral("format"), QStringLiteral("png")}}}};
            QFile file(root.filePath(QStringLiteral("recipe.json")));
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return QImage();
            file.write(QJsonDocument(recipe).toJson());
            file.close();
            QProcess proc;
            proc.setProcessEnvironment(env);
            proc.start(installed, {QStringLiteral("--recipe"), file.fileName(), QStringLiteral("--json")});
            if (!proc.waitForFinished(60000) || proc.exitCode() != 0) qWarning() << proc.readAll();
            return QImage(out);
        };
        const QImage without = render(QStringLiteral("without.png"));
        QVERIFY(QFile::link(QDir(QStringLiteral(RAWLAB_SOURCE_ROOT)).filePath(QStringLiteral("Shared/AnalogAssets")),
                            root.filePath(QStringLiteral("app/Shared/AnalogAssets"))));
        const QImage with = render(QStringLiteral("with.png"));
        QVERIFY(!without.isNull() && !with.isNull());
        QVERIFY(without != with);
    }

    // 各系列的档位名不同，“Heavy 2”只有两个系列有。面板换系列时必须连档位一起换，否则渲染失败。
    void filmPanelSwitchesFamiliesWithoutBreakingTheRender() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
        QQmlApplicationEngine engine;
        engine.loadFromModule(QStringLiteral("RawLabLinux"), QStringLiteral("Main"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window != nullptr);
        auto* controller = window->property("controller").value<rawlab::DevelopController*>();
        QVERIFY(controller != nullptr);
        QTemporaryDir tempDir;
        controller->setDataDir(tempDir.path());
        controller->setAutoSaveTimerEnabled(false);
        controller->setPreviewLongEdge(128);
        controller->openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
        const auto settled = [&] {
            return !controller->busy() && controller->settledEpoch() == controller->currentParamEpoch();
        };
        QTRY_VERIFY_WITH_TIMEOUT(settled(), 15000);

        auto* families = window->findChild<QQuickItem*>(QStringLiteral("analogDiffusionFamilyCombo"));
        auto* presets = window->findChild<QQuickItem*>(QStringLiteral("analogDiffusionPresetCombo"));
        auto* note = window->findChild<QQuickItem*>(QStringLiteral("analogFilmTakeoverNote"));
        QVERIFY(families != nullptr && presets != nullptr && note != nullptr);
        const int count = families->property("count").toInt();
        QVERIFY(count > 2);
        for (int index = 0; index < count; ++index) {
            controller->updateAnalogOpticalDiffusion(
                {{QStringLiteral("enabled"), true}, {QStringLiteral("family"), QStringLiteral("Shadow-Retaining Mist")},
                 {QStringLiteral("preset"), QStringLiteral("Heavy 2")}}, false);
            QTRY_VERIFY_WITH_TIMEOUT(settled(), 15000);
            QCOMPARE(presets->property("displayText").toString(), QStringLiteral("Heavy 2"));
            QVERIFY(QMetaObject::invokeMethod(families, "activated", Q_ARG(int, index)));
            QTRY_VERIFY_WITH_TIMEOUT(settled(), 15000);
            QVERIFY2(controller->errorMessage().isEmpty(), qPrintable(controller->errorMessage()));
            const QVariantMap state = controller->analogDiffusion();
            QCOMPARE(presets->property("displayText").toString(), state.value(QStringLiteral("preset")).toString());
            QCOMPARE(families->property("displayText").toString(), state.value(QStringLiteral("family")).toString());
        }

        // 再点一次已选中的系列，档位不能被重置。
        controller->updateAnalogOpticalDiffusion(
            {{QStringLiteral("family"), QStringLiteral("Shadow-Retaining Mist")},
             {QStringLiteral("preset"), QStringLiteral("Heavy 2")}}, false);
        QVERIFY(QMetaObject::invokeMethod(families, "activated", Q_ARG(int, families->property("currentIndex").toInt())));
        QCOMPARE(controller->analogDiffusion().value(QStringLiteral("preset")).toString(), QStringLiteral("Heavy 2"));

        // 长说明要折行，不能让整个面板横向滑动。
        window->show();
        QObject* dock = window->property("inspectorDock").value<QObject*>();
        QVERIFY(dock != nullptr && dock->setProperty("activeGroup", QStringLiteral("looks")));
        auto* panel = window->findChild<QQuickItem*>(QStringLiteral("analogPanel"));
        QVERIFY(panel != nullptr);
        QTRY_VERIFY(panel->isVisible());
        auto* scroll = window->findChild<QQuickItem*>(QStringLiteral("inspectorAdjustmentsScroll"));
        QVERIFY(scroll != nullptr);
        controller->updateAnalogFilmEmulsion({{QStringLiteral("enabled"), true}}, false);
        QTRY_VERIFY(note->parentItem()->isVisible());
        QVERIFY(!note->isVisible()); // 没选外观时，没有可恢复的外观
        controller->applyBundledLook(controller->bundledLooks().constFirst().toMap().value(QStringLiteral("id")).toString());
        QTRY_VERIFY(note->property("visible").toBool());
        QTRY_VERIFY(note->height() > 0 && note->width() > 0);
        QTest::qWait(50); // 布局在下一帧才更新
        QVERIFY(scroll->property("contentWidth").toReal() <= scroll->property("availableWidth").toReal());
        QVERIFY(note->property("lineCount").toInt() > 1);

        // 本版本不认识的名字要原样显示，不能显示成列表里的别的项。
        controller->updateAnalogOpticalDiffusion(
            {{QStringLiteral("family"), QStringLiteral("Unknown Family")},
             {QStringLiteral("preset"), QStringLiteral("Unknown Grade")}}, false);
        QTRY_COMPARE(families->property("displayText").toString(), QStringLiteral("Unknown Family"));
        QTRY_COMPARE(presets->property("displayText").toString(), QStringLiteral("Unknown Grade"));
        controller->updateAnalogFilmEmulsion({{QStringLiteral("stock"), QStringLiteral("Unknown Stock")}}, false);
        auto* stock = window->findChild<QQuickItem*>(QStringLiteral("analogFilmStockCombo"));
        QVERIFY(stock != nullptr);
        QTRY_COMPARE(stock->property("displayText").toString(), QStringLiteral("Unknown Stock"));
    }

    void analogV26DynamicExtensionLifecycleAndNegativeScan() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        ScopedAnalogUnregister guard;

        rawlab::DevelopController controller;
        controller.setDataDir(tempDir.path());
        controller.setPreviewLongEdge(128);

        MockAnalogState mockState{};
        rawlab_analog_v1 provider{};
        provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
        provider.struct_size = sizeof(provider);
        provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
        provider.context = &mockState;
        provider.query_catalog_json = &mockAnalogQueryCatalog;
        provider.free_string = &mockAnalogFree;
        provider.query_ready = &mockAnalogReady;
        provider.run_diffusion_cpu = &mockRunDiffusionCpu;
        provider.run_film_cpu = &mockRunFilmCpu;
        provider.query_roi_halo_px = &mockAnalogHalo;
        QCOMPARE(sony2fuji_register_analog_extension(&provider), RAWLAB_ANALOG_OK);

        controller.refreshAnalogAvailability();
        QCOMPARE(controller.analogAvailable(), true);
        QVERIFY(!controller.analogCatalog().isEmpty());

        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        controller.openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));

        frameSpy.clear();
        controller.updateAnalogOpticalDiffusion(QVariantMap{{QStringLiteral("enabled"), true}, {QStringLiteral("intensity"), 1.25}}, false);
        controller.updateAnalogFilmEmulsion(
            QVariantMap{
                {QStringLiteral("enabled"), true},
                {QStringLiteral("stock"), QStringLiteral("Portra 160")},
                {QStringLiteral("output_mode"), QStringLiteral("negative_scan")},
                {QStringLiteral("negative_scan"), QVariantMap{{QStringLiteral("exposure_ev"), 0.5}, {QStringLiteral("contrast"), 1.2}}}
            },
            false
        );
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        QVERIFY(controller.errorMessage().isEmpty());
        QVERIFY(mockState.diffusionCalls >= 1);
        QVERIFY(mockState.filmCalls >= 1);
        QVERIFY(mockState.lastFilmJson.find("negative_scan") != std::string::npos);

        QVERIFY(controller.flushPendingSave());
        rawlab::DevelopController reloaded;
        reloaded.setDataDir(tempDir.path());
        reloaded.openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
        QCOMPARE(reloaded.analogFilm().value(QStringLiteral("enabled")).toBool(), true);
        QCOMPARE(reloaded.analogFilm().value(QStringLiteral("output_mode")).toString(), QStringLiteral("negative_scan"));
        QVERIFY(reloaded.worker().waitForIdle(5000));
    }

    void jpegEstimateAndAsyncWideGamutExportSucceed() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        rawlab::DevelopController controller;
        controller.setDataDir(tempDir.path());
        controller.setPreviewLongEdge(256);

        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        controller.openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));

        frameSpy.clear();
        controller.setExposureEv(0.45, false);
        controller.setContrast(0.15, false);
        controller.setVibrance(0.20, false);
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));

        const QVariantMap est = controller.estimateJpegSize(
            92,
            static_cast<int>(SONY2FUJI_EXPORT_COLOR_DISPLAY_P3),
            0
        );
        QCOMPARE(est.value(QStringLiteral("valid")).toBool(), true);
        const quint64 estBytes = est.value(QStringLiteral("estimatedBytes")).toULongLong();
        const quint64 minBytes = est.value(QStringLiteral("minBytes")).toULongLong();
        const quint64 maxBytes = est.value(QStringLiteral("maxBytes")).toULongLong();
        QVERIFY(estBytes > 0u);
        QVERIFY(minBytes <= estBytes && estBytes <= maxBytes);

        // 1. Export JPEG (Display P3, Q92, Standard output sharpening)
        const QString jpgOut = QDir(tempDir.path()).filePath(QStringLiteral("out_p3.jpg"));
        QSignalSpy exportSpy(&controller, &rawlab::DevelopController::exportFinished);
        controller.startExport(
            jpgOut,
            0,
            static_cast<int>(SONY2FUJI_EXPORT_COLOR_DISPLAY_P3),
            92,
            static_cast<int>(SONY2FUJI_TIFF_COMPRESSION_DEFLATE),
            0,
            static_cast<int>(SONY2FUJI_OUTPUT_SHARPENING_STANDARD),
            false,
            false
        );
        QVERIFY(exportSpy.wait(30000));
        QCOMPARE(exportSpy.first().at(0).toBool(), true);
        QFile jpgFile(jpgOut);
        QVERIFY(jpgFile.open(QIODevice::ReadOnly));
        const QByteArray jpgBytes = jpgFile.readAll();
        QVERIFY(jpgBytes.size() > 1024);
        QCOMPARE(static_cast<uint8_t>(jpgBytes[0]), uint8_t(0xFF));
        QCOMPARE(static_cast<uint8_t>(jpgBytes[1]), uint8_t(0xD8));

        // Verify exported JPEG decodes cleanly through lutools raster decoder.
        sony2fuji_buffer decodedJpg{};
        QCOMPARE(sony2fuji_load_display_image(jpgOut.toUtf8().constData(), &decodedJpg), SONY2FUJI_STATUS_OK);
        QVERIFY(decodedJpg.width > 0u && decodedJpg.height > 0u);
        sony2fuji_release_buffer(&decodedJpg);

        // 2. Export 16-bit TIFF (ProPhoto RGB, Deflate)
        const QString tifDeflateOut = QDir(tempDir.path()).filePath(QStringLiteral("out_prophoto_deflate.tif"));
        exportSpy.clear();
        controller.startExport(
            tifDeflateOut,
            1,
            static_cast<int>(SONY2FUJI_EXPORT_COLOR_PROPHOTO_RGB),
            92,
            static_cast<int>(SONY2FUJI_TIFF_COMPRESSION_DEFLATE),
            0,
            static_cast<int>(SONY2FUJI_OUTPUT_SHARPENING_OFF),
            false,
            false
        );
        QVERIFY(exportSpy.wait(30000));
        QCOMPARE(exportSpy.first().at(0).toBool(), true);
        QFile tifFile(tifDeflateOut);
        QVERIFY(tifFile.open(QIODevice::ReadOnly));
        const QByteArray tifBytes = tifFile.readAll();
        QVERIFY(tifBytes.size() > 2048);
        QVERIFY2(hasTiff16BitsPerSample(tifBytes), "Expected 16-bit TIFF BitsPerSample == 16");

        // 3. Export 16-bit TIFF (Display P3, LZW)
        const QString tifLzwOut = QDir(tempDir.path()).filePath(QStringLiteral("out_p3_lzw.tif"));
        exportSpy.clear();
        controller.startExport(
            tifLzwOut,
            1,
            static_cast<int>(SONY2FUJI_EXPORT_COLOR_DISPLAY_P3),
            92,
            static_cast<int>(SONY2FUJI_TIFF_COMPRESSION_LZW),
            0,
            static_cast<int>(SONY2FUJI_OUTPUT_SHARPENING_OFF),
            false,
            false
        );
        QVERIFY(exportSpy.wait(30000));
        QCOMPARE(exportSpy.first().at(0).toBool(), true);
        QFile tifLzwFile(tifLzwOut);
        QVERIFY(tifLzwFile.open(QIODevice::ReadOnly));
        QVERIFY(hasTiff16BitsPerSample(tifLzwFile.readAll()));
    }

    void sameSessionReloadPreservesUnknownFieldsAndSharpening() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = QDir(tempDir.path()).filePath(QStringLiteral("xdg-same-session"));
        const QString editsDir = QDir(dataDir).filePath(QStringLiteral("Edits"));
        QVERIFY(QDir().mkpath(editsDir));

        const QString srcDng = fixturePath(QStringLiteral("bayer-demosaic.dng"));
        const QString photoA = QDir(tempDir.path()).filePath(QStringLiteral("photoA.dng"));
        const QString photoB = QDir(tempDir.path()).filePath(QStringLiteral("photoB.dng"));
        QVERIFY(QFile::copy(srcDng, photoA));
        QVERIFY(QFile::copy(srcDng, photoB));

        const QJsonObject idA = buildPosixIdentity(photoA);
        const QString keyA = idA.value(QStringLiteral("path")).toString();
        QJsonObject settingsA;
        settingsA.insert(QStringLiteral("settingsVersion"), 2);
        settingsA.insert(QStringLiteral("exposure"), 0.25);
        settingsA.insert(QStringLiteral("sharpening"), 0.65);  // Canonical V2 wire scale [0..2]
        QJsonObject stateA{{QStringLiteral("filmID"), QString()}, {QStringLiteral("futureStateKey"), QStringLiteral("keep-state")}, {QStringLiteral("settings"), settingsA}};
        QJsonObject recA{{QStringLiteral("identity"), idA}, {QStringLiteral("state"), stateA}, {QStringLiteral("wrapperExtra"), QStringLiteral("keep-wrap")}};
        QJsonObject root{{QStringLiteral("version"), 1}, {QStringLiteral("records"), QJsonObject{{keyA, recA}}}};
        const QString jsonPath = QDir(editsDir).filePath(QStringLiteral("edits.json"));
        {
            QFile f(jsonPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
        }

        auto readDbRec = [&](const QString& key) -> QJsonObject {
            sony2fuji_store* nativeStore = nullptr;
            const sony2fuji_status openSt = sony2fuji_store_open(
                dataDir.toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &nativeStore);
            if (openSt != SONY2FUJI_STATUS_OK || nativeStore == nullptr) {
                return {};
            }
            int32_t found = 0;
            sony2fuji_blob blob{};
            QJsonObject out;
            if (sony2fuji_edits_get(nativeStore, key.toUtf8().constData(), 0, &found, &blob) == SONY2FUJI_STATUS_OK && found != 0 && blob.data != nullptr) {
                out = QJsonDocument::fromJson(QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))).object();
            }
            sony2fuji_release_blob(&blob);
            sony2fuji_store_close(nativeStore);
            return out;
        };

        // Open A -> edit -> flush -> switch to B -> switch back to A (same session, loads from edits.db!) -> edit -> reset.
        rawlab::DevelopController controller;
        controller.setDataDir(dataDir);
        controller.setPreviewLongEdge(128);
        controller.openFile(photoA);
        controller.setExposureEv(0.45, false);
        QVERIFY(controller.flushPendingSave());
        {
            const QJsonObject firstRec = readDbRec(keyA);
            QVERIFY(!firstRec.isEmpty());
            const double sharpAfterFirst = firstRec.value(QStringLiteral("state")).toObject()
                .value(QStringLiteral("settings")).toObject().value(QStringLiteral("sharpening")).toDouble();
            qInfo() << "[sharpening-check] after_first_save=" << sharpAfterFirst;
            QVERIFY2(
                std::abs(sharpAfterFirst - 0.65) < 1e-3,
                qPrintable(QStringLiteral("sharpening decayed after first save to %1").arg(sharpAfterFirst))
            );
        }
        controller.openFile(photoB);
        controller.openFile(photoA);  // Reloads from edits.db
        controller.setExposureEv(0.65, false);
        QVERIFY(controller.flushPendingSave());

        // Before reset: managed sharpening reloaded from edits.db must stay at canonical 0.65 (65% UI, NOT decayed 100x to 0.0065!).
        {
            const QJsonObject midRec = readDbRec(keyA);
            QVERIFY(!midRec.isEmpty());
            const double sharpBeforeReset = midRec.value(QStringLiteral("state")).toObject()
                .value(QStringLiteral("settings")).toObject().value(QStringLiteral("sharpening")).toDouble();
            qInfo() << "[sharpening-check] after_second_save=" << sharpBeforeReset;
            QVERIFY2(
                std::abs(sharpBeforeReset - 0.65) < 1e-3,
                qPrintable(QStringLiteral("sharpening decayed before reset to %1").arg(sharpBeforeReset))
            );
        }

        // After resetAdjustments: unknown fields remain preserved while managed sharpening resets to 0.
        controller.resetAdjustments();
        QVERIFY(controller.worker().waitForIdle(5000));

        const QJsonObject afterRec = readDbRec(keyA);
        QVERIFY(!afterRec.isEmpty());
        const QJsonObject afterUnk = afterRec.value(QStringLiteral("unknown_slices")).toObject();
        QCOMPARE(afterUnk.value(QStringLiteral("record_wrapperExtra")).toString(), QStringLiteral("keep-wrap"));
        QCOMPARE(afterUnk.value(QStringLiteral("record")).toObject().value(QStringLiteral("futureStateKey")).toString(), QStringLiteral("keep-state"));
        const double sharpAfter = afterRec.value(QStringLiteral("state")).toObject()
            .value(QStringLiteral("settings")).toObject().value(QStringLiteral("sharpening")).toDouble();
        QVERIFY2(std::abs(sharpAfter - 0.0) < 1e-3, qPrintable(QStringLiteral("expected reset sharpening 0, got %1").arg(sharpAfter)));
    }

    void malformedEditsJsonRefusesOverwriteAndCustomProcessingPersists() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = QDir(tempDir.path()).filePath(QStringLiteral("xdg-malformed"));
        const QString editsDir = QDir(dataDir).filePath(QStringLiteral("Edits"));
        QVERIFY(QDir().mkpath(editsDir));

        const QString photo = QDir(tempDir.path()).filePath(QStringLiteral("proc.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photo));

        // 1. Non-default processing settings on a neutral photo must persist and survive resetAdjustments().
        {
            rawlab::DevelopController c1;
            c1.setDataDir(dataDir);
            c1.setPreviewLongEdge(128);
            c1.openFile(photo);
            c1.setProcessingVersion(3);
            c1.setExposureMode(0);  // scene
            QVERIFY(c1.flushPendingSave());
            c1.resetAdjustments();
            QVERIFY(c1.worker().waitForIdle(5000));
        }
        {
            rawlab::DevelopController c2;
            c2.setDataDir(dataDir);
            c2.setPreviewLongEdge(128);
            c2.openFile(photo);
            QCOMPARE(c2.processingVersion(), 3);
            QCOMPARE(c2.exposureMode(), 0);
            QVERIFY(c2.worker().waitForIdle(5000));
        }

        // 2. Malformed edits.json: saving into edits.db succeeds and leaves the malformed edits.json untouched byte-for-byte.
        const QString jsonPath = QDir(editsDir).filePath(QStringLiteral("edits.json"));
        const QByteArray corrupted = "{ \"version\": 1, \"records\": BROKEN_JSON";
        {
            QFile f(jsonPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(corrupted);
        }
        rawlab::DevelopController c3;
        c3.setDataDir(dataDir);
        c3.setPreviewLongEdge(128);
        c3.openFile(photo);
        c3.setExposureEv(1.1, false);
        QVERIFY(c3.flushPendingSave());
        QFile afterCorrupt(jsonPath);
        QVERIFY(afterCorrupt.open(QIODevice::ReadOnly));
        QCOMPARE(afterCorrupt.readAll(), corrupted);
    }

    void asShotWbProbeAndMasterRecipeTintNoDoubleApply() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        rawlab::DevelopController controller;
        controller.setDataDir(tempDir.path());
        controller.setPreviewLongEdge(128);
        QSignalSpy frameSpy(&controller, &rawlab::DevelopController::frameReady);
        controller.openFile(fixturePath(QStringLiteral("bayer-demosaic.dng")));
        QVERIFY(frameSpy.wait(15000));
        QVERIFY(controller.worker().waitForIdle(5000));
        QVERIFY2(controller.hasAsShotWb(), "RAW photo must report real as-shot WB from core");

        // Apply Master Recipe -> toggle Custom -> toggle As Shot: wbTint must restore recipe tintDelta, NOT asShotTint.
        controller.applyMasterRecipe(QStringLiteral("hamada_daylight_v2"));
        const double recipeTint = controller.wbTint();
        controller.setWbMode(static_cast<int>(SONY2FUJI_WB_TEMPERATURE));
        controller.setWbMode(0);
        QVERIFY(std::abs(controller.wbTint() - recipeTint) < 1e-4);

        // Verify unknown Analog keys are stripped from buildCanonicalEditStateJson so core validates cleanly.
        rawlab::DarkroomState analogState{};
        analogState.filmEmulsion = rawlab::AnalogFilmState::fromJson(QJsonObject{
            {QStringLiteral("enabled"), true},
            {QStringLiteral("exposure_ev"), -3.8},
            {QStringLiteral("futureUnknownV99"), 123},
            {QStringLiteral("grain"), QJsonObject{{QStringLiteral("enabled"), true}, {QStringLiteral("amount"), 2.4}}}
        });
        QVERIFY(std::abs(analogState.filmEmulsion.exposureEv - (-3.8)) < 1e-5);
        QVERIFY(std::abs(analogState.filmEmulsion.grainAmount - 2.4) < 1e-5);
        const QJsonObject coreFilm = analogState.filmEmulsion.toJson(false);
        QVERIFY(!coreFilm.contains(QStringLiteral("futureUnknownV99")));
        QVERIFY(analogState.filmEmulsion.toJson(true).contains(QStringLiteral("futureUnknownV99")));
    }

    void previewDisplayAndLegacyPreviewExposureModes() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = QDir(tempDir.path()).filePath(QStringLiteral("xdg-exp"));
        const QString photoLegacy = QDir(tempDir.path()).filePath(QStringLiteral("legacy.dng"));
        const QString photoNew = QDir(tempDir.path()).filePath(QStringLiteral("new.dng"));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photoLegacy));
        QVERIFY(QFile::copy(fixturePath(QStringLiteral("bayer-demosaic.dng")), photoNew));

        rawlab::CatalogRepository catalog;
        rawlab::EditStoreBridge bridge;
        bridge.setDataDir(dataDir);

        // 1. Legacy preview record reads back as preview (1) and stays preview after re-save.
        rawlab::DarkroomState legacyIn{};
        legacyIn.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
        QVERIFY(bridge.savePhotoEdit(photoLegacy, legacyIn, false));
        rawlab::DarkroomState legacyLoaded{};
        QVERIFY(bridge.loadPhotoEdit(photoLegacy, catalog, legacyLoaded, nullptr, false));
        QCOMPARE(legacyLoaded.params.exposureMode, static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW));
        QVERIFY(bridge.savePhotoEdit(photoLegacy, legacyLoaded, false));
        rawlab::DarkroomState legacyResaved{};
        QVERIFY(bridge.loadPhotoEdit(photoLegacy, catalog, legacyResaved, nullptr, false));
        QCOMPARE(legacyResaved.params.exposureMode, static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW));

        // 2. New preview_display (3) default round-trips through store, RFB1 TLV, and schema_version 29 recipe.
        rawlab::DarkroomState newIn{};
        QCOMPARE(newIn.params.exposureMode, static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY));
        newIn.params.exposureEv = 0.25f;
        QVERIFY(bridge.savePhotoEdit(photoNew, newIn, false));
        rawlab::DarkroomState newLoaded{};
        QVERIFY(bridge.loadPhotoEdit(photoNew, catalog, newLoaded, nullptr, false));
        QCOMPARE(newLoaded.params.exposureMode, static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY));

        const std::vector<uint8_t> tlv = rawlab::encodeFullSnapshot(newLoaded.params);
        uint32_t tlvExpMode = 999u;
        size_t off = 16u;
        while (off + 8u <= tlv.size()) {
            uint16_t tag = 0;
            uint32_t len = 0;
            std::memcpy(&tag, tlv.data() + off, 2);
            std::memcpy(&len, tlv.data() + off + 4, 4);
            off += 8u;
            if (tag == 0x0201u && len == 4u && off + 4u <= tlv.size()) {
                std::memcpy(&tlvExpMode, tlv.data() + off, 4);
                break;
            }
            off += len;
        }
        QCOMPARE(tlvExpMode, static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY));

        const std::string recipeStr = rawlab::buildCanonicalEditStateJson(newLoaded, catalog, false, photoNew, nullptr);
        const QJsonObject recipeRoot = QJsonDocument::fromJson(QByteArray::fromStdString(recipeStr)).object();
        QCOMPARE(recipeRoot.value(QStringLiteral("schema_version")).toInt(), 29);
        QCOMPARE(recipeRoot.value(QStringLiteral("edits")).toObject().value(QStringLiteral("exposure")).toObject().value(QStringLiteral("mode")).toString(),
                 QStringLiteral("preview_display"));
        QJsonObject validateObj = recipeRoot;
        validateObj.insert(QStringLiteral("output"), QJsonObject{{QStringLiteral("path"), QStringLiteral("/tmp/out.jpg")}, {QStringLiteral("format"), QStringLiteral("jpeg")}});
        const QByteArray validateBytes = QJsonDocument(validateObj).toJson(QJsonDocument::Compact);
        sony2fuji_blob errBlob{};
        const sony2fuji_status vSt = sony2fuji_edit_recipe_validate_json(validateBytes.constData(), &errBlob);
        sony2fuji_release_blob(&errBlob);
        QCOMPARE(vSt, SONY2FUJI_STATUS_OK);

        // Raster stays sensor / schema_version 5.
        const std::string rasterStr = rawlab::buildCanonicalEditStateJson(newLoaded, catalog, true, QStringLiteral("/tmp/in.jpg"), nullptr);
        const QJsonObject rasterRoot = QJsonDocument::fromJson(QByteArray::fromStdString(rasterStr)).object();
        QCOMPARE(rasterRoot.value(QStringLiteral("schema_version")).toInt(), 5);
        QCOMPARE(rasterRoot.value(QStringLiteral("edits")).toObject().value(QStringLiteral("exposure")).toObject().value(QStringLiteral("mode")).toString(),
                 QStringLiteral("sensor"));
    }
};

QTEST_MAIN(DarkroomExportTests)
#include "darkroom_export_tests.moc"
