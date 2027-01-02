#include "Bridge/SubjectMask/SubjectMaskCore.h"
#include "Bridge/SubjectMask/SubjectMaskLensMark.h"
#include "Bridge/SubjectMask/SubjectMaskState.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTest>

using namespace rawlab;
using Phase = SubjectMaskPhase;
using Notice = SubjectMaskNotice;
using Outcome = SubjectMaskOutcome;
using Level = SubjectMaskLevel;

Q_DECLARE_METATYPE(rawlab::SubjectMaskNotice)
Q_DECLARE_METATYPE(rawlab::SubjectMaskOutcome)
Q_DECLARE_METATYPE(rawlab::AiModelErrorCode)

namespace {

std::shared_ptr<const RasterMaskParams> raster(const QString& source = QStringLiteral("birefnet-lite-1024/subject/1")) {
    return RasterMaskParams::fromJson(QJsonObject{
        {QStringLiteral("width"), 4}, {QStringLiteral("height"), 4}, {QStringLiteral("encoding"), QStringLiteral("zlib-r8")},
        {QStringLiteral("data"), QStringLiteral("AAAA")}, {QStringLiteral("source"), source}});
}

QString sourceOf(const RasterMaskParams& mask) { return mask.json.value(QStringLiteral("source")).toString(); }

LocalMaskStackState stackWith(const QStringList& sources) {
    LocalMaskStackState stack;
    for (const QString& source : sources) {
        LocalMaskLayerState layer;
        MaskComponentState component;
        component.kind = MaskComponentKind::Raster;
        component.raster = raster(source);
        layer.components.push_back(component);
        stack.layers.push_back(layer);
    }
    return stack;
}

SubjectMaskDetection found(Outcome outcome, Level level = Level::Fine) {
    SubjectMaskDetection out;
    out.outcome = outcome;
    out.level = level;
    if (outcome == Outcome::Ok) out.raster = raster();
    return out;
}

// 照片、界面和后台都由测试控制。
struct Rig {
    std::optional<SubjectMaskPhoto> photo = SubjectMaskPhoto{QStringLiteral("/a.dng"), 1u, QStringLiteral(";lens=off"), 0u};
    bool ready = true;
    bool handsFree = true;
    bool full = false;
    LocalMaskStackState masks;
    std::vector<std::pair<Level, SubjectMaskCancel>> detects, downloads;
    std::vector<QString> layers;  // 加进去的蒙版的 source
    std::vector<SubjectMaskTarget> targets;
    int changes = 0;
    SubjectMaskState state{SubjectMaskHost{
        [this] { return photo; }, [this] { return ready; }, [this] { return ready && handsFree; },
        [this](Level level, const SubjectMaskCancel& cancel) { detects.emplace_back(level, cancel); },
        [this](Level level, const SubjectMaskCancel& cancel) { downloads.emplace_back(level, cancel); },
        [](Level) { return uint64_t{81862212}; },
        [this](const std::shared_ptr<const RasterMaskParams>& mask, SubjectMaskTarget target) {
            if (full) return false;
            layers.push_back(sourceOf(*mask));
            targets.push_back(target);
            state.sync(masks);  // 真实的界面加完图层会马上通知编辑内容变了
            return true;
        },
        [this] { ++changes; }}};

    Rig() { state.sync(masks); }
    void answer(const SubjectMaskDetection& result) { state.finishDetect(detects.back().second, result); }
    void needModel(Level level = Level::Fine) {
        state.select();
        answer(found(Outcome::ModelMissing, level));
    }
};

}  // namespace

class SubjectMaskStateTests : public QObject {
    Q_OBJECT

private slots:
    void resultBecomesOneLayerWithTheLensMark() {
        Rig rig;
        QVERIFY(rig.state.canSelect());
        rig.state.select();
        QCOMPARE(rig.state.phase(), Phase::Detecting);
        QVERIFY(!rig.state.canSelect());
        rig.state.select();  // 识别期间再点没有用
        QCOMPARE(rig.detects.size(), size_t{1});
        QCOMPARE(rig.detects[0].first, Level::Fine);
        rig.answer(found(Outcome::Ok));
        QCOMPARE(rig.layers, (std::vector<QString>{QStringLiteral("birefnet-lite-1024/subject/1;lens=off")}));
        QCOMPARE(rig.targets, (std::vector<SubjectMaskTarget>{SubjectMaskTarget::Subject}));
        QCOMPARE(rig.state.phase(), Phase::Idle);
        QCOMPARE(rig.state.notice(), Notice::None);
        rig.answer(found(Outcome::Ok));
        QCOMPARE(rig.layers.size(), size_t{1});

        // 选择背景走同一条识别与下载链路，写回时保留 Background 目标。
        rig.state.select(SubjectMaskTarget::Background);
        rig.answer(found(Outcome::ModelMissing, Level::Balanced));
        QCOMPARE(rig.state.phase(), Phase::NeedsModel);
        rig.state.download();
        rig.state.finishDownload(rig.downloads.back().second, {});
        QCOMPARE(rig.state.phase(), Phase::Detecting);
        rig.answer(found(Outcome::Ok, Level::Balanced));
        QCOMPARE(rig.targets.back(), SubjectMaskTarget::Background);
    }

    void cancelledResultIsDropped() {
        Rig rig;
        rig.state.select();
        const auto first = rig.detects[0].second;
        rig.state.cancel();
        QVERIFY(first->load());
        QCOMPARE(rig.state.phase(), Phase::Idle);
        rig.state.select();
        rig.state.finishDetect(first, found(Outcome::Ok));  // 迟到的旧结果不能算进新的一次
        QVERIFY(rig.layers.empty());
        QCOMPARE(rig.state.phase(), Phase::Detecting);
        rig.answer(found(Outcome::Ok));
        QCOMPARE(rig.layers.size(), size_t{1});
    }

    void anotherPhotoStopsTheDetection_data() {
        QTest::addColumn<int>("kind");
        QTest::newRow("another file") << 0;
        QTest::newRow("opened again") << 1;
        QTest::newRow("closed") << 2;
    }
    void anotherPhotoStopsTheDetection() {
        QFETCH(int, kind);
        for (const bool told : {true, false}) {  // 结果可能比换照片的通知先到
            Rig rig;
            rig.state.select();
            if (kind == 0) rig.photo->path = QStringLiteral("/b.dng");
            else if (kind == 1) rig.photo->epoch = 2u;
            else rig.photo.reset();
            if (told) {
                rig.state.sync(rig.masks);
                QVERIFY(rig.detects[0].second->load());
            }
            rig.answer(found(Outcome::Ok));
            QVERIFY(rig.layers.empty());
            QCOMPARE(rig.state.phase(), Phase::Idle);
            QCOMPARE(rig.state.notice(), Notice::None);
        }
    }

    void changedPictureDropsTheResult_data() {
        QTest::addColumn<bool>("lens");
        QTest::addColumn<bool>("waiting");
        QTest::newRow("lens, while detecting") << true << false;
        QTest::newRow("X3F mode, while detecting") << false << false;
        QTest::newRow("lens, while waiting to write") << true << true;
        QTest::newRow("X3F mode, while waiting to write") << false << true;
    }
    void changedPictureDropsTheResult() {
        QFETCH(bool, lens);
        QFETCH(bool, waiting);
        Rig rig;
        rig.handsFree = !waiting;
        rig.state.select();
        if (waiting) rig.answer(found(Outcome::Ok));
        if (lens) rig.photo->lensMark = QStringLiteral(";lens=ed07aff9");
        else rig.photo->x3fMode = 1u;
        rig.state.sync(rig.masks);
        rig.handsFree = true;
        if (waiting) rig.state.tryWrite();
        else rig.answer(found(Outcome::Ok));
        QVERIFY(rig.layers.empty());
        QCOMPARE(rig.state.phase(), Phase::Idle);
        QCOMPARE(rig.state.notice(), Notice::Outdated);
        rig.state.sync(rig.masks);
        QCOMPARE(rig.state.notice(), Notice::Outdated);
    }

    void resultWaitsUntilTheHandsAreFree() {
        Rig rig;
        rig.state.select();
        rig.handsFree = false;
        rig.answer(found(Outcome::Ok));
        QVERIFY(rig.layers.empty());
        QVERIFY(rig.state.waitingToWrite());
        QCOMPARE(rig.state.phase(), Phase::Detecting);
        rig.state.tryWrite();
        QVERIFY(rig.layers.empty());
        rig.handsFree = true;
        rig.state.tryWrite();
        QCOMPARE(rig.layers.size(), size_t{1});
        QVERIFY(!rig.state.waitingToWrite());
        rig.state.tryWrite();
        QCOMPARE(rig.layers.size(), size_t{1});

        rig.state.select();
        rig.handsFree = false;
        rig.answer(found(Outcome::Ok));
        rig.state.cancel();
        rig.handsFree = true;
        rig.state.tryWrite();
        QCOMPARE(rig.layers.size(), size_t{1});
    }

    void fullStackIsExplained() {
        Rig rig;
        rig.full = true;
        rig.state.select();
        rig.answer(found(Outcome::Ok));
        QCOMPARE(rig.state.phase(), Phase::Idle);
        QCOMPARE(rig.state.notice(), Notice::StackFull);
        rig.full = false;
        rig.state.select();
        QCOMPARE(rig.state.notice(), Notice::None);
    }

    void failuresAreExplained_data() {
        QTest::addColumn<Outcome>("outcome");
        QTest::addColumn<Notice>("notice");
        QTest::addColumn<bool>("again");
        QTest::newRow("no subject") << Outcome::NoSubject << Notice::NoSubject << true;
        QTest::newRow("unsupported") << Outcome::Unsupported << Notice::Unsupported << false;
        QTest::newRow("out of memory") << Outcome::OutOfMemory << Notice::OutOfMemory << true;
        QTest::newRow("too complex") << Outcome::MaskTooLarge << Notice::TooComplex << true;
        QTest::newRow("device gone") << Outcome::DeviceMissing << Notice::DeviceMissing << true;
        QTest::newRow("failed") << Outcome::Failed << Notice::Failed << true;
    }
    void failuresAreExplained() {
        QFETCH(Outcome, outcome);
        QFETCH(Notice, notice);
        QFETCH(bool, again);
        Rig rig;
        rig.state.select();
        rig.answer(found(outcome));
        QCOMPARE(rig.state.phase(), Phase::Idle);
        QCOMPARE(rig.state.notice(), notice);
        QCOMPARE(rig.state.canSelect(), again);
        // 与这张照片有关的说明不跟到下一张；设备不支持则一直有效。
        rig.photo->path = QStringLiteral("/b.dng");
        rig.state.sync(rig.masks);
        QCOMPARE(rig.state.notice(), again ? Notice::None : Notice::Unsupported);
    }

    void downloadLeadsToTheDetection() {
        Rig rig;
        rig.needModel(Level::Balanced);
        QCOMPARE(rig.state.phase(), Phase::NeedsModel);
        QCOMPARE(rig.state.missingLevel(), Level::Balanced);
        QVERIFY(rig.state.levelLowered());
        rig.state.download();
        QCOMPARE(rig.state.phase(), Phase::Downloading);
        QCOMPARE(rig.downloads.back().first, Level::Balanced);
        QCOMPARE(rig.state.totalMegabytes(), 82);
        const auto request = rig.downloads.back().second;
        rig.state.reportDownload(request, AiModelInstallStage::Downloading, 40'600'000u);
        QCOMPARE(rig.state.doneMegabytes(), 41);
        const int changes = rig.changes;
        rig.state.reportDownload(request, AiModelInstallStage::Downloading, 40'700'000u);
        QCOMPARE(rig.changes, changes);  // 显示的数字没变就不用刷新界面
        rig.state.reportDownload(request, AiModelInstallStage::Verifying, 0u);
        QCOMPARE(rig.state.phase(), Phase::Installing);
        rig.state.finishDownload(request, {});
        // 只用刚下载的这一档：内存又够用更细的一档时，不能马上再要求下载一次。
        QCOMPARE(rig.state.phase(), Phase::Detecting);
        QCOMPARE(rig.detects.back().first, Level::Balanced);
        rig.answer(found(Outcome::Ok, Level::Balanced));
        QCOMPARE(rig.layers.size(), size_t{1});
        rig.state.select();
        QCOMPARE(rig.detects.back().first, Level::Fine);
    }

    void downloadSurvivesAnotherPhotoWithoutSelecting() {
        Rig rig;
        rig.needModel();
        QVERIFY(!rig.state.levelLowered());
        rig.state.download();
        rig.photo->path = QStringLiteral("/b.dng");
        rig.state.sync(rig.masks);
        QCOMPARE(rig.state.phase(), Phase::Downloading);
        QVERIFY(!rig.downloads.back().second->load());
        rig.state.finishDownload(rig.downloads.back().second, {});
        QCOMPARE(rig.state.phase(), Phase::Idle);
        QCOMPARE(rig.detects.size(), size_t{1});

        Rig busy;  // 正在裁剪或对比时下完，也不自动识别
        busy.needModel();
        busy.state.download();
        busy.ready = false;
        busy.state.finishDownload(busy.downloads.back().second, {});
        QCOMPARE(busy.state.phase(), Phase::Idle);
        QCOMPARE(busy.detects.size(), size_t{1});
    }

    void questionAboutTheModelBelongsToThePhoto() {
        Rig rig;
        rig.needModel();
        rig.photo->path = QStringLiteral("/b.dng");
        rig.state.sync(rig.masks);
        QCOMPARE(rig.state.phase(), Phase::Idle);
        rig.state.download();
        QVERIFY(rig.downloads.empty());
    }

    void downloadCanBeCancelledAndTriedAgain() {
        Rig rig;
        rig.needModel();
        rig.state.download();
        const auto request = rig.downloads.back().second;
        rig.state.cancel();
        QVERIFY(request->load());
        rig.state.reportDownload(request, AiModelInstallStage::Downloading, 80'000'000u);
        rig.state.finishDownload(request, aiModelFailure(AiModelErrorCode::Cancelled));
        QCOMPARE(rig.state.phase(), Phase::Idle);
        QCOMPARE(rig.state.notice(), Notice::None);
        rig.needModel();
        rig.state.download();
        QCOMPARE(rig.state.doneMegabytes(), 0);
        QCOMPARE(rig.downloads.size(), size_t{2});
    }

    void downloadFailuresAreExplained_data() {
        QTest::addColumn<AiModelErrorCode>("code");
        QTest::addColumn<Notice>("notice");
        QTest::newRow("offline") << AiModelErrorCode::NetworkUnavailable << Notice::DownloadInterrupted;
        QTest::newRow("timeout") << AiModelErrorCode::NetworkTimeout << Notice::DownloadInterrupted;
        QTest::newRow("not uploaded yet") << AiModelErrorCode::HttpStatus << Notice::DownloadUnavailable;
        QTest::newRow("unsafe address") << AiModelErrorCode::InsecureUrl << Notice::DownloadUnavailable;
        QTest::newRow("catalog") << AiModelErrorCode::InvalidCatalog << Notice::DownloadUnavailable;
        QTest::newRow("size") << AiModelErrorCode::ArchiveSizeMismatch << Notice::DownloadDamaged;
        QTest::newRow("digest") << AiModelErrorCode::ArchiveDigestMismatch << Notice::DownloadDamaged;
        QTest::newRow("archive") << AiModelErrorCode::UnsafeArchive << Notice::DownloadDamaged;
        QTest::newRow("members") << AiModelErrorCode::PackageVerificationFailed << Notice::DownloadDamaged;
        QTest::newRow("no space") << AiModelErrorCode::InsufficientDiskSpace << Notice::DownloadNoSpace;
        QTest::newRow("disk full") << AiModelErrorCode::DiskFull << Notice::DownloadNotSaved;
        QTest::newRow("not writable") << AiModelErrorCode::FileSystem << Notice::DownloadNotSaved;
    }
    void downloadFailuresAreExplained() {
        QFETCH(AiModelErrorCode, code);
        QFETCH(Notice, notice);
        Rig rig;
        rig.needModel();
        rig.state.download();
        AiModelResult failure = aiModelFailure(code);
        failure->requiredBytes = 250'000'000u;
        rig.state.finishDownload(rig.downloads.back().second, failure);
        QCOMPARE(rig.state.phase(), Phase::NeedsModel);  // 可以直接再点下载
        QCOMPARE(rig.state.notice(), notice);
        QCOMPARE(rig.state.requiredMegabytes(), 250);
        rig.state.download();
        QCOMPARE(rig.state.notice(), Notice::None);
    }

    void masksFromAnotherLensSettingAskToSelectAgain() {
        Rig rig;
        rig.masks = stackWith({QStringLiteral("vision/subject/1;lens=ed07aff9")});  // 别的平台做的
        rig.state.sync(rig.masks);
        QCOMPARE(rig.state.notice(), Notice::Outdated);
        rig.state.select();
        QCOMPARE(rig.state.notice(), Notice::None);
        rig.answer(found(Outcome::NoSubject));
        QCOMPARE(rig.state.notice(), Notice::NoSubject);
        rig.state.sync(rig.masks);
        QCOMPARE(rig.state.notice(), Notice::NoSubject);
        // 镜头设置又变了，上一次的说明不再有意义。
        rig.photo->lensMark = QStringLiteral(";lens=120443e4");
        rig.state.sync(rig.masks);
        QCOMPARE(rig.state.notice(), Notice::Outdated);
        rig.photo->lensMark = QStringLiteral(";lens=ed07aff9");
        rig.state.sync(rig.masks);
        QCOMPARE(rig.state.notice(), Notice::None);
    }

    void onlyWellFormedMarksAreCompared() {
        const QString now = QStringLiteral(";lens=ed07aff9");
        QVERIFY(!subjectMasksMisaligned({}, now));
        QVERIFY(!subjectMasksMisaligned(stackWith({QStringLiteral("vision/subject/1")}), now));
        QVERIFY(!subjectMasksMisaligned(stackWith({QStringLiteral("tool;lens=ED07AFF9"), QStringLiteral("tool;lens=1234"),
                                                   QStringLiteral("tool;lens=")}), now));
        QVERIFY(subjectMasksMisaligned(stackWith({QStringLiteral("a;lens=off")}), now));
        QVERIFY(subjectMasksMisaligned(stackWith({QStringLiteral("a;lens=ed07aff9;lens=off")}), now));
        // 重新选过一次以后，留着的旧蒙版不该让提醒一直挂着。
        QVERIFY(!subjectMasksMisaligned(stackWith({QStringLiteral("a;lens=off"), QStringLiteral("a") + now}), now));
    }

    void sourceThatWouldGetTooLongStaysAsItIs() {
        QCOMPARE(sourceOf(*withSubjectLensMark(*raster(QString(50, u's')), QStringLiteral(";lens=ed07aff9"))),
                 QString(50, u's') + QStringLiteral(";lens=ed07aff9"));
        const auto unmarked = withSubjectLensMark(*raster(QString(51, u's')), QStringLiteral(";lens=ed07aff9"));
        QVERIFY(unmarked->isValid());
        QCOMPARE(sourceOf(*unmarked), QString(51, u's'));
    }

    // 与 Mac 逐字相同，换设备打开才不会误报。数字要用编辑记录里的双精度原值。
    void lensMarksMatchTheSharedFixture() {
        QFile file(QStringLiteral(RAWLAB_SOURCE_ROOT "/Shared/fixtures/subject-lens-marks-v1.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonArray cases = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("cases")).toArray();
        QVERIFY(cases.size() > 20);
        int negativeZero = 0;
        for (const QJsonValue& value : cases) {
            const QJsonObject c = value.toObject();
            // Qt 的 JSON 会把系数 -0.0 读成 0；真实照片不会有这样的系数。
            if (c.value(QStringLiteral("mark")) == QStringLiteral(";lens=a8818857")) {
                ++negativeZero;
                continue;
            }
            QJsonObject lens{{QStringLiteral("distortion"), c.value(QStringLiteral("distortion"))},
                             {QStringLiteral("autoCrop"), c.value(QStringLiteral("autoCrop"))}};
            for (const char* key : {"focalLength", "cropFactor"}) {
                const QString name = QString::fromLatin1(key);
                if (!c.value(name).isNull()) lens.insert(name, c.value(name));
            }
            DarkroomState state;
            state.preservedSettings.insert(QStringLiteral("lensCorrection"), lens);
            state.params.lensCorrection.distortion = c.value(QStringLiteral("distortion")).toBool();
            state.params.lensCorrection.autoCrop = c.value(QStringLiteral("autoCrop")).toBool();
            const QString profile = c.value(QStringLiteral("profile")).toString();
            state.params.lensCorrection.manual = !profile.isEmpty();
            if (!profile.startsWith(QStringLiteral("__"))) state.params.lensCorrection.profileId = profile.toStdString();
            QCOMPARE(subjectLensMark(state), c.value(QStringLiteral("mark")).toString());
        }
        QCOMPARE(negativeZero, 1);
    }

    void lensCorrectionCountsOnlyWhereItWorks() {
        DarkroomState state;
        state.params.lensCorrection.distortion = true;
        QCOMPARE(subjectLensMark(state), QStringLiteral(";lens=ed07aff9"));
        state.params.x3fInput = true;
        state.params.x3fMode = SONY2FUJI_X3F_LEGACY;
        QCOMPARE(subjectLensMark(state), QStringLiteral(";lens=ed07aff9"));
        state.params.x3fMode = SONY2FUJI_X3F_NORMAL;
        QCOMPARE(subjectLensMark(state), QStringLiteral(";lens=off"));
        state.params.x3fInput = false;
        state.params.rasterInput = true;
        QCOMPARE(subjectLensMark(state), QStringLiteral(";lens=off"));
    }

    // 识别用的图与裁剪、风格和局部调整无关，位置却要和蒙版坐标完全一致。
    void pictureIsNeutralAndUncropped() {
        const CatalogRepository catalog;
        DarkroomState plain;
        plain.params.exposureEv = 0.7f;
        DarkroomState edited = plain;
        SdrDevelopParams& p = edited.params;
        p.geometry.quarterTurns = 1;
        p.geometry.cropX = 0.25;
        p.geometry.cropWidth = 0.5;
        p.saturation = -1.0f;
        p.contrast = 1.0f;
        p.sharpening = 2.0f;
        p.waveletDenoise.enabled = true;
        p.aiDenoiseEnabled = true;
        p.exportColorSpace = SONY2FUJI_EXPORT_COLOR_DISPLAY_P3;
        p.localMasks = stackWith({QStringLiteral("a")});
        edited.filmEmulsion.enabled = true;
        const QImage expected = picture(plain, catalog);
        const QImage actual = picture(edited, catalog);
        QVERIFY(!expected.isNull());
        QVERIFY(expected.width() > 0 && std::max(expected.width(), expected.height()) <= 2048);
        QCOMPARE(actual.size(), expected.size());
        QVERIFY(actual == expected);

        // 曝光留着：太暗的照片调亮以后才认得出主体。
        plain.params.exposureEv = -3.0f;
        QVERIFY(picture(plain, catalog) != expected);
    }

    void pictureStopsWhenCancelled() {
        SubjectMaskRequest request = requestFor({}, CatalogRepository());
        request.cancelled = std::make_shared<std::atomic<bool>>(true);
        QString error;
        QVERIFY(renderSubjectPicture(request, &error).isNull());
        QVERIFY(!error.isEmpty());
    }

    void ordinaryPhotoIsShrunkToTheLimit() {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("wide.png"));
        QImage image(3000, 1000, QImage::Format_RGB888);
        image.fill(QColor(200, 100, 50));
        QVERIFY(image.save(path));
        QString error;
        const QImage rendered = ordinaryPicture(path, &error);
        QVERIFY2(!rendered.isNull(), qPrintable(error));
        QCOMPARE(rendered.width(), 2048);
        QVERIFY(std::abs(rendered.height() - 683) <= 1);
        QVERIFY(near(rendered.pixelColor(1000, 300), QColor(200, 100, 50), 2));
    }

    // 带增益图的手机 HDR 照片在编辑器里能打开，就要能选择主体；识别用的是看到的那张 SDR 图。
    void phoneHdrPhotoUsesItsSdrImage_data() {
        QTest::addColumn<QString>("file");
        QTest::addColumn<bool>("chart");
        QTest::newRow("Apple gain map") << QStringLiteral("chart-apple-gainmap.heic") << true;
        QTest::newRow("ISO gain map") << QStringLiteral("chart-iso-gainmap.heic") << true;
        QTest::newRow("Apple JPEG") << QStringLiteral("apple-legacy-macos26.jpg") << false;
    }
    void phoneHdrPhotoUsesItsSdrImage() {
        QFETCH(QString, file);
        QFETCH(bool, chart);
        QString error;
        const QImage rendered = ordinaryPicture(QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/hdr/") + file, &error);
        QVERIFY2(!rendered.isNull(), qPrintable(error));
        if (!chart) return;
        QCOMPARE(rendered.size(), QSize(128, 64));
        QVERIFY(near(rendered.pixelColor(56, 16), QColor(118, 118, 118), 5));  // 线性 0.18 的灰，HDR 版本亮到 4 倍
    }

private:
    static SubjectMaskRequest requestFor(const DarkroomState& state, const CatalogRepository& catalog) {
        const QString path = QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/bayer-demosaic.dng");
        SubjectMaskRequest request;
        request.photoPath = path.toStdString();
        request.gpuMode = SONY2FUJI_GPU_OFF;
        request.editStateJson = buildSessionEditStateJson(subjectPictureState(state, catalog), catalog, false, path, nullptr);
        return request;
    }
    static QImage picture(const DarkroomState& state, const CatalogRepository& catalog) {
        return renderSubjectPicture(requestFor(state, catalog));
    }
    static QImage ordinaryPicture(const QString& path, QString* error) {
        DarkroomState state;
        state.params.rasterInput = true;
        SubjectMaskRequest request;
        request.photoPath = path.toStdString();
        request.rasterPhoto = true;
        request.gpuMode = SONY2FUJI_GPU_OFF;
        const CatalogRepository catalog;
        request.editStateJson = buildSessionEditStateJson(subjectPictureState(state, catalog), catalog, true, path, nullptr);
        return renderSubjectPicture(request, error);
    }
    static bool near(const QColor& a, const QColor& b, int limit) {
        return std::abs(a.red() - b.red()) <= limit && std::abs(a.green() - b.green()) <= limit && std::abs(a.blue() - b.blue()) <= limit;
    }
};

QTEST_GUILESS_MAIN(SubjectMaskStateTests)
#include "subject_mask_state_tests.moc"
