#include "Bridge/DevelopController.h"
#include "Bridge/EditStoreBridge.h"
#include "Bridge/Workflow/WorkflowController.h"
#include "Workspace/ThumbnailCache.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <memory>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

using namespace rawlab;

namespace {

QString fixture(const char* name) {
    return QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/") + QString::fromLatin1(name);
}

const char* const kHdrPhoto = "hdr/chart-apple-gainmap.heic";
const char* const kPqPhoto = "hdr/chart-pq.heic";

// 图卡左上起第二块是线性 0.18 的灰，第八块是线性 (0.7, 0.5, 0.1)。HDR 版本在同一处亮到 4 倍。
bool showsSdrChart(const QImage& image) {
    if (image.width() != 128 || image.height() != 64) return false;
    const auto near = [&](int x, int y, double r, double g, double b) {
        const auto encoded = [](double v) { return 255.0 * (1.055 * std::pow(v, 1 / 2.4) - 0.055); };
        const QColor c = image.pixelColor(x, y);
        return std::abs(c.red() - encoded(r)) <= 5 && std::abs(c.green() - encoded(g)) <= 5 &&
               std::abs(c.blue() - encoded(b)) <= 5;
    };
    return near(56, 16, 0.18, 0.18, 0.18) && near(120, 48, 0.7, 0.5, 0.1);
}

}  // namespace

// 带增益图的 HDR 照片在 Linux 上按 SDR 底图打开、编辑和导出。
class HdrAsSdrTests : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> dir_;

    QString copyPhoto(const char* name, const QString& as) const {
        const QString path = QFileInfo(dir_->path()).canonicalFilePath() + QLatin1Char('/') + as;
        return QFile::copy(fixture(name), path) ? path : QString();
    }
    QString dataDir() const { return dir_->filePath(QStringLiteral("data")); }

    std::unique_ptr<DevelopController> open(const QString& photo) const {
        auto controller = std::make_unique<DevelopController>();
        controller->setDataDir(dataDir());
        controller->setGpuMode(SONY2FUJI_GPU_OFF);
        controller->setAutoSaveTimerEnabled(false);
        controller->openFile(photo);
        (void)QTest::qWaitFor([&] { return controller->settledEpoch() > 0u || !controller->errorMessage().isEmpty(); }, 15000);
        return controller;
    }

    template <typename Action>
    bool withStore(Action action) const {
        sony2fuji_store* store = nullptr;
        if (sony2fuji_store_open(dataDir().toUtf8().constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) != SONY2FUJI_STATUS_OK) {
            return false;
        }
        const bool ok = action(store);
        sony2fuji_store_close(store);
        return ok;
    }

    QJsonObject storedRecord(const QString& photo) const {
        QJsonObject record;
        (void)withStore([&](sony2fuji_store* store) {
            int32_t found = 0;
            sony2fuji_blob blob{};
            (void)sony2fuji_edits_get(store, photo.toUtf8().constData(), 0, &found, &blob);
            record = QJsonDocument::fromJson(
                QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))).object();
            sony2fuji_release_blob(&blob);
            return true;
        });
        return record;
    }
    QJsonObject storedSettings(const QString& photo) const {
        return storedRecord(photo)[QStringLiteral("state")].toObject()[QStringLiteral("settings")].toObject();
    }

    // 其他客户端留下的记录：照片处在 HDR 编辑模式。
    bool storeHdrRecord(const QString& photo, bool isRaster, const QJsonObject& hdr) const {
        EditStoreBridge bridge;
        bridge.setDataDir(dataDir());
        DarkroomState state;
        state.params.exposureEv = 0.25f;
        if (!bridge.savePhotoEdit(photo, state, isRaster)) return false;
        QJsonObject record = storedRecord(photo);
        QJsonObject stateObj = record[QStringLiteral("state")].toObject();
        QJsonObject settings = stateObj[QStringLiteral("settings")].toObject();
        settings[QStringLiteral("hdr")] = hdr;
        stateObj[QStringLiteral("settings")] = settings;
        record[QStringLiteral("state")] = stateObj;
        return withStore([&](sony2fuji_store* store) {
            return sony2fuji_edits_upsert(store, photo.toUtf8().constData(),
                                          QJsonDocument(record).toJson(QJsonDocument::Compact).constData()) == SONY2FUJI_STATUS_OK;
        }) && storedSettings(photo)[QStringLiteral("hdr")].toObject() == hdr;
    }

private slots:
    void initTestCase() { QQuickStyle::setStyle(QStringLiteral("Basic")); }
    void init() {
        dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(dir_->isValid());
        qputenv("RAWLAB_DATA_DIR", dataDir().toUtf8());
    }

    void statusBarTellsThatAnHdrPhotoIsEditedAsSdr() {
        QLocale::setDefault(QLocale(QStringLiteral("de_DE")));
        QQmlApplicationEngine engine;
        engine.loadFromModule("RawLabLinux", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        auto* controller = window->property("controller").value<DevelopController*>();
        controller->setGpuMode(SONY2FUJI_GPU_OFF);
        auto* label = window->findChild<QQuickItem*>(QStringLiteral("hdrAsSdrLabel"));
        QVERIFY(label);
        QVERIFY(!label->isVisible());

        controller->openFile(fixture(kHdrPhoto));
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > 0u, 15000);
        QVERIFY2(controller->errorMessage().isEmpty(), qPrintable(controller->errorMessage()));
        QVERIFY(label->isVisible());
        const QString tip = QQmlProperty(label, QStringLiteral("ToolTip.text"), qmlContext(label)).read().toString();
        QCOMPARE(tip, controller->trKey(QStringLiteral("HDR 照片，按 SDR 编辑和导出")));

        controller->openFile(fixture("golden-raster.png"));
        QVERIFY(!label->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(controller->settledEpoch() > 0u, 15000);
        QVERIFY(!label->isVisible());
        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
    }

    void photoWithoutAnSdrImageKeepsTheErrorPath() {
        const auto controller = open(fixture(kPqPhoto));
        QVERIFY(!controller->errorMessage().isEmpty());
        QVERIFY(!controller->isHdrPhoto());
    }

    void firstSavedEditSwitchesOnlyTheHdrModeToSdr() {
        const QString photo = copyPhoto(kHdrPhoto, QStringLiteral("phone.heic"));
        const QJsonObject hdr{{QStringLiteral("mode"), QStringLiteral("hdr")},
                              {QStringLiteral("exposure"), 1.5},
                              {QStringLiteral("laterField"), QJsonObject{{QStringLiteral("a"), 7}}}};
        QVERIFY(storeHdrRecord(photo, true, hdr));

        const auto controller = open(photo);
        QVERIFY2(controller->errorMessage().isEmpty(), qPrintable(controller->errorMessage()));
        QVERIFY(controller->flushPendingSave());
        QCOMPARE(storedSettings(photo)[QStringLiteral("hdr")].toObject(), hdr);

        controller->setExposureEv(0.5, false);
        QVERIFY(controller->flushPendingSave());
        QJsonObject expected = hdr;
        expected[QStringLiteral("mode")] = QStringLiteral("sdr");
        QCOMPARE(storedSettings(photo)[QStringLiteral("hdr")].toObject(), expected);
        QCOMPARE(storedSettings(photo)[QStringLiteral("exposure")].toDouble(), 0.5);
    }

    void editWithoutAnHdrRecordWritesNoHdrObject() {
        const QString photo = copyPhoto(kHdrPhoto, QStringLiteral("phone.heic"));
        const auto controller = open(photo);
        controller->setExposureEv(0.5, false);
        QVERIFY(controller->flushPendingSave());
        QCOMPARE(storedSettings(photo)[QStringLiteral("exposure")].toDouble(), 0.5);
        QVERIFY(!storedSettings(photo).contains(QStringLiteral("hdr")));
    }

    void rawPhotoKeepsItsHdrMode() {
        const QString photo = copyPhoto("bayer-demosaic.dng", QStringLiteral("camera.dng"));
        const QJsonObject hdr{{QStringLiteral("mode"), QStringLiteral("hdr")}, {QStringLiteral("exposure"), 1.5}};
        QVERIFY(storeHdrRecord(photo, false, hdr));
        const auto controller = open(photo);
        controller->setExposureEv(0.5, false);
        QVERIFY(controller->flushPendingSave());
        QCOMPARE(storedSettings(photo)[QStringLiteral("exposure")].toDouble(), 0.5);
        QCOMPARE(storedSettings(photo)[QStringLiteral("hdr")].toObject(), hdr);
    }

    // 照片状态信号表示换了照片，会中断正在拖动的曲线；认出 HDR 照片时不能再发一次。
    void firstFrameOfAnHdrPhotoIsNotAPhotoChange() {
        DevelopController controller;
        controller.setDataDir(dataDir());
        controller.setGpuMode(SONY2FUJI_GPU_OFF);
        controller.openFile(copyPhoto(kHdrPhoto, QStringLiteral("phone.heic")));
        QSignalSpy photoChanges(&controller, &DevelopController::photoStateChanged);
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
        QVERIFY(controller.isHdrPhoto());
        QCOMPARE(photoChanges.count(), 0);
    }

    void exportedTiffOpensAsAnOrdinaryPhoto() {
        const auto controller = open(copyPhoto(kHdrPhoto, QStringLiteral("phone.heic")));
        QSignalSpy exported(controller.get(), &DevelopController::exportFinished);
        const QString tiff = dir_->filePath(QStringLiteral("phone.tif"));
        controller->startExport(tiff, static_cast<int>(ExportOptions::Format::Tiff16),
                                static_cast<int>(SONY2FUJI_EXPORT_COLOR_SRGB), 95, 0, 0, 0, false, false);
        QVERIFY(exported.wait(30000));
        QVERIFY(exported.first().at(0).toBool());

        const auto reopened = open(tiff);
        QVERIFY2(reopened->errorMessage().isEmpty(), qPrintable(reopened->errorMessage()));
        QVERIFY(reopened->settledEpoch() > 0u);
        QVERIFY(!reopened->isHdrPhoto());
    }

    void exportsAndThumbnailsUseTheSdrImage() {
        const QString photo = copyPhoto(kHdrPhoto, QStringLiteral("phone.heic"));
        const auto controller = open(photo);

        QSignalSpy exported(controller.get(), &DevelopController::exportFinished);
        const QString single = dir_->filePath(QStringLiteral("single.jpg"));
        controller->startExport(single, 0, static_cast<int>(SONY2FUJI_EXPORT_COLOR_SRGB), 95, 0, 0, 0, false, false);
        QVERIFY(exported.wait(30000));
        QVERIFY(exported.first().at(0).toBool());
        QVERIFY(showsSdrChart(QImage(single)));

        const QString outDir = dir_->filePath(QStringLiteral("batch"));
        controller->workflow()->selectPhotoSingle(photo);
        QVERIFY(controller->workflow()->startBatchExport(outDir, {}, 0, 0, 0, 95, 0, 0, 0, false, false));
        QVERIFY(controller->workflow()->waitForBatchExportFinished(30000));
        QTRY_COMPARE_WITH_TIMEOUT(controller->workflow()->batchExportSucceeded(), 1, 5000);
        QVERIFY(showsSdrChart(QImage(QDir(outDir).filePath(QStringLiteral("phone.jpg")))));

        QImage thumbnail;
        auto& cache = ThumbnailCache::shared();
        cache.clearAll();
        cache.requestThumbnail(photo, 0, dataDir(), 1u, [&](const ThumbnailKey&, const QImage& image) { thumbnail = image; });
        QVERIFY(cache.waitForIdle(15000));
        QVERIFY(showsSdrChart(thumbnail));
    }
};

QTEST_MAIN(HdrAsSdrTests)
#include "hdr_as_sdr_tests.moc"
