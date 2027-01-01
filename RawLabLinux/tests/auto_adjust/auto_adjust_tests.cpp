#include "Bridge/AutoAdjust/AutoAdjustController.h"
#include "Bridge/AutoAdjust/AutoAdjustTypes.h"
#include "Bridge/DevelopController.h"
#include "Bridge/Store/SharedEditStore.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>

using namespace rawlab;

namespace {

QString fixturePath(const char* rel) {
    return QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/") + QString::fromLatin1(rel);
}

QString findSony2FujiCli() {
    const QString base = QStringLiteral(RAWLAB_LUTOOLS_BUILD_DIR);
    for (const QString& rel : {QStringLiteral("/bin/sony2fuji"), QStringLiteral("/sony2fuji")}) {
        const QFileInfo fi(base + rel);
        if (fi.exists() && fi.isExecutable()) return fi.absoluteFilePath();
    }
    return {};
}

QString createDarkGreenJpeg(const QDir& dir, const QString& name) {
    QImage img(240, 180, QImage::Format_RGB888);
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            const double fx = static_cast<double>(x) / static_cast<double>(img.width() - 1);
            const double base = 0.03 + 0.22 * fx;
            const int r = std::clamp(static_cast<int>(std::lround(base * 0.90 * 255.0)), 0, 255);
            const int g = std::clamp(static_cast<int>(std::lround(base * 1.12 * 255.0)), 0, 255);
            const int b = std::clamp(static_cast<int>(std::lround(base * 0.90 * 255.0)), 0, 255);
            img.setPixelColor(x, y, QColor(r, g, b));
        }
    }
    const QString path = dir.filePath(name);
    return img.save(path, "JPEG", 95) ? path : QString();
}

// 生成带高频细条纹、棋盘格和亮暗点阵的 JPEG，用于验证不同预览长边不会影响全尺寸自动调整结果。
QString createFineTexturedJpeg(const QDir& dir, const QString& name) {
    constexpr int w = 1200;
    constexpr int h = 900;
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double fx = static_cast<double>(x) / static_cast<double>(w - 1);
            const double fy = static_cast<double>(y) / static_cast<double>(h - 1);
            const double stripe = (x % 3 == 0) ? 1.0 : 0.0;
            const double checker = (((x / 2) + (y / 2)) & 1) == 0 ? 1.0 : 0.0;
            const double fineDot = (x % 5 == 1 && y % 5 == 2) ? 1.0 : 0.0;
            const double base = 0.05 + 0.16 * fx + 0.10 * fy;
            const double r = std::clamp(base * (0.72 + 0.65 * stripe) + 0.55 * fineDot, 0.0, 1.0);
            const double g = std::clamp(base * (0.88 + 0.55 * checker) + 0.12 * stripe, 0.0, 1.0);
            const double b = std::clamp(base * (0.66 + 0.70 * (1.0 - checker)) + 0.35 * fineDot, 0.0, 1.0);
            img.setPixelColor(x, y, QColor(
                static_cast<int>(std::lround(r * 255.0)),
                static_cast<int>(std::lround(g * 255.0)),
                static_cast<int>(std::lround(b * 255.0))
            ));
        }
    }
    const QString path = dir.filePath(name);
    return img.save(path, "JPEG", 95) ? path : QString();
}

QString createNearlyBlackPng(const QDir& dir, const QString& name) {
    QImage img(160, 120, QImage::Format_RGB888);
    img.fill(QColor(0, 0, 0));
    const QString path = dir.filePath(name);
    return img.save(path, "PNG") ? path : QString();
}

struct CliAutoAdjustValues {
    double exposureEv = 0.0;
    QString wbMode;
    double wbTemp = 6500.0;
    double wbTint = 0.0;
    double contrast = 0.0;
    double highlights = 0.0;
    double shadows = 0.0;
    double blackPoint = 0.0;
    double whitePoint = 0.0;
    double vibrance = 0.0;
};

bool runCliAutoAdjust(const QString& cliPath, const QString& photoPath, CliAutoAdjustValues& out, QString& errOut) {
    QProcess proc;
    proc.start(cliPath, {QStringLiteral("--auto-adjust"), photoPath, QStringLiteral("--gpu"), QStringLiteral("off"), QStringLiteral("--json")});
    if (!proc.waitForFinished(30000)) {
        errOut = QStringLiteral("sony2fuji --auto-adjust timed out");
        return false;
    }
    const QByteArray stdOut = proc.readAllStandardOutput();
    if (proc.exitCode() != 0) {
        errOut = QString::fromUtf8(stdOut) + QString::fromUtf8(proc.readAllStandardError());
        return false;
    }
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(stdOut, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        errOut = QStringLiteral("Invalid JSON from CLI: ") + parseErr.errorString();
        return false;
    }
    const QJsonObject root = doc.object();
    if (!root.value(QStringLiteral("ok")).toBool(false)) {
        errOut = QStringLiteral("CLI returned ok=false: ") + QString::fromUtf8(stdOut);
        return false;
    }
    const QJsonObject payload = root.value(QStringLiteral("result")).toObject();
    if (!payload.contains(QStringLiteral("edits"))) {
        errOut = QStringLiteral("CLI JSON missing result.edits: ") + QString::fromUtf8(stdOut);
        return false;
    }
    const QJsonObject edits = payload.value(QStringLiteral("edits")).toObject();
    const QJsonObject exp = edits.value(QStringLiteral("exposure")).toObject();
    const QJsonObject wb = edits.value(QStringLiteral("white_balance")).toObject();
    const QJsonObject tone = edits.value(QStringLiteral("tone")).toObject();
    const QJsonObject color = edits.value(QStringLiteral("color")).toObject();

    out = CliAutoAdjustValues{};
    out.exposureEv = exp.value(QStringLiteral("ev")).toDouble(0.0);
    out.wbMode = wb.value(QStringLiteral("mode")).toString();
    if (out.wbMode == QStringLiteral("temperature")) {
        out.wbTemp = wb.value(QStringLiteral("temperature_kelvin")).toDouble(6500.0);
        out.wbTint = wb.value(QStringLiteral("tint")).toDouble(0.0);
    } else if (out.wbMode == QStringLiteral("relative")) {
        out.wbTemp = wb.value(QStringLiteral("relative_temperature")).toDouble(6500.0);
        out.wbTint = wb.value(QStringLiteral("relative_tint")).toDouble(0.0);
    }
    out.contrast = tone.contains(QStringLiteral("contrast")) ? (tone.value(QStringLiteral("contrast")).toDouble(1.0) - 1.0) : 0.0;
    // 配方里 tone.highlights 为正值压暗，Linux 控制器里 highlights 为界面方向（负值压暗）。
    out.highlights = tone.contains(QStringLiteral("highlights")) ? -tone.value(QStringLiteral("highlights")).toDouble(0.0) : 0.0;
    out.shadows = tone.value(QStringLiteral("shadows")).toDouble(0.0);
    out.blackPoint = tone.value(QStringLiteral("black_point")).toDouble(0.0);
    out.whitePoint = tone.value(QStringLiteral("white_point")).toDouble(0.0);
    out.vibrance = color.value(QStringLiteral("vibrance")).toDouble(0.0);
    return true;
}

void waitAutoAdjustIdle(DevelopController& ctrl, int timeoutMs = 15000) {
    QTRY_VERIFY_WITH_TIMEOUT(!ctrl.autoAdjust()->running() && !ctrl.busy(), timeoutMs);
}

void openAndSettle(DevelopController& ctrl, const QString& path, int timeoutMs = 15000) {
    ctrl.openFile(path);
    QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u && !ctrl.busy(), timeoutMs);
}

}  // namespace

class AutoAdjustTests final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QLocale::setDefault(QLocale(QStringLiteral("zh_CN")));
    }

    void testPureMappingFourWbModesAndDisabledReasons() {
        // 1. 不支持原因（HDR、v1、v2、伪红外 X3F）与允许组合
        QCOMPARE(autoAdjustDisabledReasonKey(true, 5u, false, SONY2FUJI_X3F_NORMAL),
                 QStringLiteral("HDR 模式暂不支持自动调整。"));
        QCOMPARE(autoAdjustDisabledReasonKey(false, 1u, false, SONY2FUJI_X3F_NORMAL),
                 QStringLiteral("自动调整仅支持处理版本 v3 及以上。"));
        QCOMPARE(autoAdjustDisabledReasonKey(false, 2u, false, SONY2FUJI_X3F_NORMAL),
                 QStringLiteral("自动调整仅支持处理版本 v3 及以上。"));
        QCOMPARE(autoAdjustDisabledReasonKey(false, 5u, true, SONY2FUJI_X3F_LEGACY),
                 QStringLiteral("伪红外模式暂不支持自动调整。"));
        QVERIFY(autoAdjustDisabledReasonKey(false, 3u, false, SONY2FUJI_X3F_LEGACY).isEmpty());
        QVERIFY(autoAdjustDisabledReasonKey(false, 5u, true, SONY2FUJI_X3F_NORMAL).isEmpty());

        // 2. WB_UNAVAILABLE 保持原有白平衡不动，其余非基础项也不动
        DarkroomState base{};
        base.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        base.params.wbTempKelvin = 7200.0f;
        base.params.wbTint = -18.0f;
        base.params.saturation = 0.22f;
        base.params.sCurve = 0.35f;
        base.params.sharpening = 0.6f;
        base.params.waveletDenoise = WaveletDenoiseState{true, 12.0f, 45.0f, 55.0f};
        base.params.geometry.cropWidth = 0.8;
        base.params.geometry.straightenDegrees = 2.5;
        base.lookKind = QStringLiteral("builtin");
        base.lookId = QStringLiteral("sample-look");
        base.params.lookStrength = 0.7f;
        LocalMaskLayerState mask{};
        mask.id = "m1";
        mask.name = "Mask 1";
        base.params.localMasks.layers.push_back(mask);
        SpotHealItemState heal{};
        heal.id = "s1";
        base.params.spotHeal.items.push_back(heal);

        AutoAdjustEstimate est{};
        est.exposure = 0.754;
        est.whiteBalance = AutoAdjustWbKind::Unavailable;
        est.contrast = 0.125;
        est.highlights = -0.354;
        est.shadows = 0.256;
        est.blackPoint = -0.104;
        est.whitePoint = 0.086;
        est.vibrance = 0.184;

        const DarkroomState applied = applyAutoAdjustEstimate(est, base, false);
        QVERIFY(std::abs(applied.params.exposureEv - 0.75f) < 1e-5f);
        QVERIFY(std::abs(applied.params.contrast - 0.13f) < 1e-5f);
        QVERIFY(std::abs(applied.params.highlights - (-0.35f)) < 1e-5f);
        QVERIFY(std::abs(applied.params.shadows - 0.26f) < 1e-5f);
        QVERIFY(std::abs(applied.params.blackPoint - (-0.10f)) < 1e-5f);
        QVERIFY(std::abs(applied.params.whitePoint - 0.09f) < 1e-5f);
        QVERIFY(std::abs(applied.params.vibrance - 0.18f) < 1e-5f);
        QCOMPARE(applied.params.wbMode, static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE));
        QCOMPARE(applied.params.wbTempKelvin, 7200.0f);
        QCOMPARE(applied.params.wbTint, -18.0f);
        // 非八项基础滑杆必须原样不动
        QCOMPARE(applied.params.saturation, base.params.saturation);
        QCOMPARE(applied.params.sCurve, base.params.sCurve);
        QCOMPARE(applied.params.sharpening, base.params.sharpening);
        QCOMPARE(applied.params.waveletDenoise, base.params.waveletDenoise);
        QCOMPARE(applied.params.geometry, base.params.geometry);
        QCOMPARE(applied.lookKind, base.lookKind);
        QCOMPARE(applied.lookId, base.lookId);
        QCOMPARE(applied.params.lookStrength, base.params.lookStrength);
        QCOMPARE(applied.params.localMasks, base.params.localMasks);
        QCOMPARE(applied.params.spotHeal, base.params.spotHeal);

        // 3. WB_AS_SHOT 切回拍摄时白平衡并采用相机原白平衡
        AutoAdjustEstimate asShotEst{};
        asShotEst.whiteBalance = AutoAdjustWbKind::AsShot;
        asShotEst.asShotTemperature = 5300.0;
        asShotEst.asShotTint = 6.0;
        const DarkroomState asShotApplied = applyAutoAdjustEstimate(
            asShotEst, base, false, std::make_pair(5150.0, 4.0)
        );
        QCOMPARE(asShotApplied.params.wbMode, 0u);
        QCOMPARE(asShotApplied.params.wbTempKelvin, 5150.0f);
        QCOMPARE(asShotApplied.params.wbTint, 4.0f);

        // 4. WB_TEMPERATURE 切到自定义色温并取整
        AutoAdjustEstimate tempEst{};
        tempEst.whiteBalance = AutoAdjustWbKind::Temperature;
        tempEst.temperature = 5849.6;
        tempEst.tint = 11.4;
        const DarkroomState tempApplied = applyAutoAdjustEstimate(tempEst, base, false);
        QCOMPARE(tempApplied.params.wbMode, static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE));
        QCOMPARE(tempApplied.params.wbTempKelvin, 5850.0f);
        QCOMPARE(tempApplied.params.wbTint, 11.0f);

        // 5. WB_RELATIVE：v5 栅格色调限幅 [-100, 100]，v4 栅格保留 [-150, 150]
        AutoAdjustEstimate relEst{};
        relEst.whiteBalance = AutoAdjustWbKind::Relative;
        relEst.temperature = 7000.0;
        relEst.tint = 135.0;
        DarkroomState v5Raster{};
        v5Raster.params.processingVersion = 5u;
        const DarkroomState relV5 = applyAutoAdjustEstimate(relEst, v5Raster, true);
        QCOMPARE(relV5.params.wbMode, 0u);
        QCOMPARE(relV5.params.wbTempKelvin, 7000.0f);
        QCOMPARE(relV5.params.wbTint, 100.0f);

        DarkroomState v4Raster{};
        v4Raster.params.processingVersion = 4u;
        const DarkroomState relV4 = applyAutoAdjustEstimate(relEst, v4Raster, true);
        QCOMPARE(relV4.params.wbTint, 135.0f);

        // 6. 失败文案格式（全黑/不支持、X3F 详情、普通失败）
        QCOMPARE(formatAutoAdjustFailureMessage(SONY2FUJI_STATUS_UNSUPPORTED, {}, {}),
                 QStringLiteral("画面几乎全黑或暂不支持自动调整。"));
        QCOMPARE(formatAutoAdjustFailureMessage(SONY2FUJI_STATUS_UNSUPPORTED, QStringLiteral("X3F detail"), {}),
                 QStringLiteral("X3F detail"));
        QCOMPARE(formatAutoAdjustFailureMessage(SONY2FUJI_STATUS_PROCESSING_ERROR, {}, QStringLiteral("boom")),
                 QStringLiteral("无法自动调整：boom"));
    }

    void testCliNumericParityRawAndJpeg() {
        const QString cli = findSony2FujiCli();
        QVERIFY2(!cli.isEmpty(), "sony2fuji CLI binary must exist in RAWLAB_LUTOOLS_BUILD_DIR");

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString rawPath = fixturePath("bayer-demosaic.dng");
        QVERIFY2(QFileInfo::exists(rawPath), qPrintable(rawPath));
        const QString jpegPath = createDarkGreenJpeg(QDir(tempDir.path()), QStringLiteral("dark-green.jpg"));
        QVERIFY(!jpegPath.isEmpty());

        auto verifyMatchesCli = [&](const QString& photoPath, bool isRaster) {
            CliAutoAdjustValues expected{};
            QString cliErr;
            QVERIFY2(runCliAutoAdjust(cli, photoPath, expected, cliErr), qPrintable(cliErr));

            DevelopController ctrl;
            ctrl.setDataDir(dataDir);
            ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
            ctrl.setPreviewLongEdge(512);
            ctrl.setAutoSaveTimerEnabled(false);
            openAndSettle(ctrl, photoPath);
            QVERIFY(ctrl.autoAdjust()->canRun());

            ctrl.autoAdjust()->trigger();
            waitAutoAdjustIdle(ctrl);
            QVERIFY2(ctrl.errorMessage().isEmpty(), qPrintable(ctrl.errorMessage()));

            QVERIFY2(std::abs(ctrl.exposureEv() - expected.exposureEv) < 1e-4,
                     qPrintable(QStringLiteral("exposureEv gui=%1 cli=%2").arg(ctrl.exposureEv()).arg(expected.exposureEv)));
            QVERIFY2(std::abs(ctrl.contrast() - expected.contrast) < 1e-4,
                     qPrintable(QStringLiteral("contrast gui=%1 cli=%2").arg(ctrl.contrast()).arg(expected.contrast)));
            QVERIFY2(std::abs(ctrl.highlights() - expected.highlights) < 1e-4,
                     qPrintable(QStringLiteral("highlights gui=%1 cli=%2").arg(ctrl.highlights()).arg(expected.highlights)));
            QVERIFY2(std::abs(ctrl.shadows() - expected.shadows) < 1e-4,
                     qPrintable(QStringLiteral("shadows gui=%1 cli=%2").arg(ctrl.shadows()).arg(expected.shadows)));
            QVERIFY2(std::abs(ctrl.blackPoint() - expected.blackPoint) < 1e-4,
                     qPrintable(QStringLiteral("blackPoint gui=%1 cli=%2").arg(ctrl.blackPoint()).arg(expected.blackPoint)));
            QVERIFY2(std::abs(ctrl.whitePoint() - expected.whitePoint) < 1e-4,
                     qPrintable(QStringLiteral("whitePoint gui=%1 cli=%2").arg(ctrl.whitePoint()).arg(expected.whitePoint)));
            QVERIFY2(std::abs(ctrl.vibrance() - expected.vibrance) < 1e-4,
                     qPrintable(QStringLiteral("vibrance gui=%1 cli=%2").arg(ctrl.vibrance()).arg(expected.vibrance)));

            if (expected.wbMode == QStringLiteral("temperature")) {
                QCOMPARE(ctrl.wbMode(), static_cast<int>(SONY2FUJI_WB_TEMPERATURE));
                QVERIFY(std::abs(ctrl.wbTempKelvin() - expected.wbTemp) < 1e-2);
                QVERIFY(std::abs(ctrl.wbTint() - expected.wbTint) < 1e-2);
            } else if (expected.wbMode == QStringLiteral("relative")) {
                QVERIFY(isRaster);
                QVERIFY(std::abs(ctrl.wbTempKelvin() - expected.wbTemp) < 1e-2);
                QVERIFY(std::abs(ctrl.wbTint() - expected.wbTint) < 1e-2);
            } else {
                QCOMPARE(ctrl.wbMode(), 0);
            }
        };

        verifyMatchesCli(rawPath, false);
        verifyMatchesCli(jpegPath, true);
        SharedEditStore::releaseForDataDir(dataDir);
    }

    void testUndoRepeatabilityUntouchedAndFlushPendingSave() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString jpegPath = createDarkGreenJpeg(QDir(tempDir.path()), QStringLiteral("undo-sample.jpg"));
        QVERIFY(!jpegPath.isEmpty());

        DevelopController ctrl;
        ctrl.setDataDir(dataDir);
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);
        openAndSettle(ctrl, jpegPath);

        // 先从中性起点测一次自动调整结果作为基准。
        ctrl.autoAdjust()->trigger();
        waitAutoAdjustIdle(ctrl);
        QVERIFY(ctrl.errorMessage().isEmpty());
        QVERIFY(ctrl.exposureEv() > 0.0);
        const SdrDevelopParams neutralAuto = ctrl.darkroomState().params;
        QCOMPARE(ctrl.undoCount(), 1);
        QVERIFY(ctrl.undoActionText().contains(QStringLiteral("自动调整")));

        // 连按两次结果完全相同，且第二次不多产生撤销步骤。
        ctrl.autoAdjust()->trigger();
        waitAutoAdjustIdle(ctrl);
        QCOMPARE(ctrl.darkroomState().params, neutralAuto);
        QCOMPARE(ctrl.undoCount(), 1);

        // 一步撤销回到原样。
        ctrl.undo();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);
        QCOMPARE(ctrl.exposureEv(), 0.0);
        QCOMPARE(ctrl.contrast(), 0.0);
        QCOMPARE(ctrl.highlights(), 0.0);
        QCOMPARE(ctrl.shadows(), 0.0);
        QCOMPARE(ctrl.blackPoint(), 0.0);
        QCOMPARE(ctrl.whitePoint(), 0.0);
        QCOMPARE(ctrl.vibrance(), 0.0);
        QCOMPARE(ctrl.wbTempKelvin(), 6500.0);
        QCOMPARE(ctrl.wbTint(), 0.0);

        // 改乱八项滑杆并设置多项“不动”的控制项，且故意不落盘（autoSaveTimer 关闭）。
        ctrl.setExposureEv(-1.5, false);
        ctrl.setContrast(0.35, false);
        ctrl.setHighlights(-0.4, false);
        ctrl.setShadows(-0.2, false);
        ctrl.setBlackPoint(0.25, false);
        ctrl.setWhitePoint(-0.2, false);
        ctrl.setVibrance(-0.3, false);
        ctrl.setSaturation(0.25, false);
        ctrl.setSCurve(0.3, false);
        ctrl.setSharpening(0.6, false);
        ctrl.setWaveletEnabled(true);
        ctrl.setWaveletLuma(18.0, false);
        ctrl.setCropRect(0.1, 0.1, 0.8, 0.8, false);
        ctrl.setHslValue(0, 0, 15.0, false);
        ctrl.setGradingWheel(0, 45.0, 20.0, false);
        ctrl.setClarity(20.0, false);
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);

        const DarkroomState beforeAuto = ctrl.darkroomState();
        const int undoBefore = ctrl.undoCount();

        // 触发自动调整：会先保存未落盘修改，再单独成一步撤销，且以原片为起点估算。
        ctrl.autoAdjust()->trigger();
        waitAutoAdjustIdle(ctrl);
        QVERIFY(ctrl.errorMessage().isEmpty());
        QCOMPARE(ctrl.undoCount(), undoBefore + 1);
        QCOMPARE(ctrl.saveStatusText(), ctrl.trKey(QStringLiteral("已保存")));

        const DarkroomState afterAuto = ctrl.darkroomState();
        QCOMPARE(afterAuto.params.exposureEv, neutralAuto.exposureEv);
        QCOMPARE(afterAuto.params.contrast, neutralAuto.contrast);
        QCOMPARE(afterAuto.params.highlights, neutralAuto.highlights);
        QCOMPARE(afterAuto.params.shadows, neutralAuto.shadows);
        QCOMPARE(afterAuto.params.blackPoint, neutralAuto.blackPoint);
        QCOMPARE(afterAuto.params.whitePoint, neutralAuto.whitePoint);
        QCOMPARE(afterAuto.params.vibrance, neutralAuto.vibrance);
        QCOMPARE(afterAuto.params.wbTempKelvin, neutralAuto.wbTempKelvin);
        QCOMPARE(afterAuto.params.wbTint, neutralAuto.wbTint);

        // 配方、外观、曲线、HSL、分级、饱和度、裁切、效果、降噪、锐化均未改动。
        QCOMPARE(afterAuto.lookKind, beforeAuto.lookKind);
        QCOMPARE(afterAuto.lookId, beforeAuto.lookId);
        QCOMPARE(afterAuto.params.saturation, beforeAuto.params.saturation);
        QCOMPARE(afterAuto.params.sCurve, beforeAuto.params.sCurve);
        QCOMPARE(afterAuto.params.toneCurve, beforeAuto.params.toneCurve);
        QCOMPARE(afterAuto.params.hsl, beforeAuto.params.hsl);
        QCOMPARE(afterAuto.params.colorGrading, beforeAuto.params.colorGrading);
        QCOMPARE(afterAuto.params.geometry, beforeAuto.params.geometry);
        QCOMPARE(afterAuto.params.effects, beforeAuto.params.effects);
        QCOMPARE(afterAuto.params.waveletDenoise, beforeAuto.params.waveletDenoise);
        QCOMPARE(afterAuto.params.sharpening, beforeAuto.params.sharpening);

        // 一步撤销恢复到自动调整前的精确状态，重做恢复自动调整后的状态。
        ctrl.undo();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);
        QCOMPARE(ctrl.darkroomState().params, beforeAuto.params);
        ctrl.redo();
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);
        QCOMPARE(ctrl.darkroomState().params, afterAuto.params);

        SharedEditStore::releaseForDataDir(dataDir);
    }

    void testRasterFullSizeIndependenceAcrossPreviewLongEdges() {
        const QString cli = findSony2FujiCli();
        QVERIFY2(!cli.isEmpty(), "sony2fuji CLI binary must exist");

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDirA = tempDir.filePath(QStringLiteral("data-a"));
        const QString dataDirB = tempDir.filePath(QStringLiteral("data-b"));
        const QString textured = createFineTexturedJpeg(QDir(tempDir.path()), QStringLiteral("fine-textured.jpg"));
        QVERIFY(!textured.isEmpty());

        CliAutoAdjustValues cliVals{};
        QString cliErr;
        QVERIFY2(runCliAutoAdjust(cli, textured, cliVals, cliErr), qPrintable(cliErr));

        auto runAtEdge = [&](const QString& dDir, int longEdge, SdrDevelopParams& out) {
            DevelopController ctrl;
            ctrl.setDataDir(dDir);
            ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
            ctrl.setPreviewLongEdge(longEdge);
            ctrl.setAutoSaveTimerEnabled(false);
            openAndSettle(ctrl, textured);
            QVERIFY(ctrl.autoAdjust()->canRun());
            ctrl.autoAdjust()->trigger();
            waitAutoAdjustIdle(ctrl);
            QVERIFY2(ctrl.errorMessage().isEmpty(), qPrintable(ctrl.errorMessage()));
            out = ctrl.darkroomState().params;
        };

        SdrDevelopParams edge380{};
        SdrDevelopParams edge720{};
        runAtEdge(dataDirA, 380, edge380);
        if (QTest::currentTestFailed()) return;
        runAtEdge(dataDirB, 720, edge720);
        if (QTest::currentTestFailed()) return;
        QVERIFY2(std::abs(edge380.exposureEv) > 1e-3 || std::abs(edge380.contrast) > 1e-3 ||
                     std::abs(edge380.highlights) > 1e-3 || std::abs(edge380.shadows) > 1e-3 ||
                     std::abs(edge380.wbTint) > 1e-2,
                 "Fine-textured JPEG must produce non-trivial auto-adjust values");

        QCOMPARE(edge380.exposureEv, edge720.exposureEv);
        QCOMPARE(edge380.contrast, edge720.contrast);
        QCOMPARE(edge380.highlights, edge720.highlights);
        QCOMPARE(edge380.shadows, edge720.shadows);
        QCOMPARE(edge380.blackPoint, edge720.blackPoint);
        QCOMPARE(edge380.whitePoint, edge720.whitePoint);
        QCOMPARE(edge380.vibrance, edge720.vibrance);
        QCOMPARE(edge380.wbTempKelvin, edge720.wbTempKelvin);
        QCOMPARE(edge380.wbTint, edge720.wbTint);

        QVERIFY(std::abs(edge380.exposureEv - cliVals.exposureEv) < 1e-4);
        QVERIFY(std::abs(edge380.contrast - cliVals.contrast) < 1e-4);
        QVERIFY(std::abs(edge380.highlights - cliVals.highlights) < 1e-4);
        QVERIFY(std::abs(edge380.shadows - cliVals.shadows) < 1e-4);
        QVERIFY(std::abs(edge380.blackPoint - cliVals.blackPoint) < 1e-4);
        QVERIFY(std::abs(edge380.whitePoint - cliVals.whitePoint) < 1e-4);
        QVERIFY(std::abs(edge380.vibrance - cliVals.vibrance) < 1e-4);

        SharedEditStore::releaseForDataDir(dataDirA);
        SharedEditStore::releaseForDataDir(dataDirB);
    }

    void testCancellationDiscardAndFailureHandling() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString dataDir = tempDir.filePath(QStringLiteral("data"));
        const QString photoA = createDarkGreenJpeg(QDir(tempDir.path()), QStringLiteral("photo-a.jpg"));
        const QString photoB = createDarkGreenJpeg(QDir(tempDir.path()), QStringLiteral("photo-b.jpg"));
        const QString blackPng = createNearlyBlackPng(QDir(tempDir.path()), QStringLiteral("black.png"));
        QVERIFY(!photoA.isEmpty() && !photoB.isEmpty() && !blackPng.isEmpty());

        DevelopController ctrl;
        ctrl.setDataDir(dataDir);
        ctrl.setGpuMode(SONY2FUJI_GPU_OFF);
        ctrl.setPreviewLongEdge(320);
        ctrl.setAutoSaveTimerEnabled(false);
        openAndSettle(ctrl, photoA);

        auto makeGatedOp = [](std::mutex& m, std::condition_variable& cv, bool& entered, bool& release, std::atomic<bool>& sawCancel) {
            return [&](const AutoAdjustJob&, const std::shared_ptr<std::atomic<bool>>& flag) -> AutoAdjustResult {
                {
                    std::lock_guard<std::mutex> lk(m);
                    entered = true;
                }
                cv.notify_all();
                {
                    std::unique_lock<std::mutex> lk(m);
                    cv.wait_for(lk, std::chrono::seconds(5), [&] { return release || flag->load(std::memory_order_acquire); });
                }
                sawCancel.store(flag->load(std::memory_order_acquire), std::memory_order_release);
                AutoAdjustResult res{};
                res.ok = true;
                res.estimate.exposure = 1.85;
                res.estimate.contrast = 0.14;
                res.estimate.whiteBalance = AutoAdjustWbKind::Relative;
                res.estimate.temperature = 7800.0;
                res.estimate.tint = 24.0;
                return res;
            };
        };

        // 1. 算到一半换照片：取消回调置位、结果作废、不报错。
        {
            std::mutex m;
            std::condition_variable cv;
            bool entered = false;
            bool release = false;
            std::atomic<bool> sawCancel{false};
            ctrl.autoAdjust()->setTestOperation(makeGatedOp(m, cv, entered, release, sawCancel));

            ctrl.autoAdjust()->trigger();
            QVERIFY(ctrl.autoAdjust()->running());
            QVERIFY(!ctrl.autoAdjust()->canRun());
            {
                std::unique_lock<std::mutex> lk(m);
                QVERIFY(cv.wait_for(lk, std::chrono::seconds(5), [&] { return entered; }));
            }

            ctrl.openFile(photoB);
            QVERIFY(!ctrl.autoAdjust()->running());
            {
                std::lock_guard<std::mutex> lk(m);
                release = true;
            }
            cv.notify_all();
            QTRY_VERIFY_WITH_TIMEOUT(ctrl.settledEpoch() >= 1u && !ctrl.busy(), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(sawCancel.load(std::memory_order_acquire), 5000);
            QCOMPARE(ctrl.exposureEv(), 0.0);
            QCOMPARE(ctrl.wbTempKelvin(), 6500.0);
            QVERIFY(ctrl.errorMessage().isEmpty());
        }

        // 2. 算到一半改滑杆：取消且作废，不覆盖用户的修改。
        {
            std::mutex m;
            std::condition_variable cv;
            bool entered = false;
            bool release = false;
            std::atomic<bool> sawCancel{false};
            ctrl.autoAdjust()->setTestOperation(makeGatedOp(m, cv, entered, release, sawCancel));

            ctrl.autoAdjust()->trigger();
            {
                std::unique_lock<std::mutex> lk(m);
                QVERIFY(cv.wait_for(lk, std::chrono::seconds(5), [&] { return entered; }));
            }

            ctrl.setExposureEv(-0.5, false);
            QVERIFY(!ctrl.autoAdjust()->running());
            {
                std::lock_guard<std::mutex> lk(m);
                release = true;
            }
            cv.notify_all();
            QTRY_VERIFY_WITH_TIMEOUT(sawCancel.load(std::memory_order_acquire), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);
            QVERIFY(std::abs(ctrl.exposureEv() - (-0.5)) < 1e-4);
            QVERIFY(ctrl.errorMessage().isEmpty());
            ctrl.resetAdjustments();
            QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);
        }

        // 3. 算到一半开始导出：取消且作废，不写参数。
        {
            std::mutex m;
            std::condition_variable cv;
            bool entered = false;
            bool release = false;
            std::atomic<bool> sawCancel{false};
            ctrl.autoAdjust()->setTestOperation(makeGatedOp(m, cv, entered, release, sawCancel));

            ctrl.autoAdjust()->trigger();
            {
                std::unique_lock<std::mutex> lk(m);
                QVERIFY(cv.wait_for(lk, std::chrono::seconds(5), [&] { return entered; }));
            }

            const QString exportOut = tempDir.filePath(QStringLiteral("exported.jpg"));
            ctrl.startExport(exportOut, 0, 0, 90, 0, 0, 0, false, false);
            QVERIFY(!ctrl.autoAdjust()->running());
            {
                std::lock_guard<std::mutex> lk(m);
                release = true;
            }
            cv.notify_all();
            QTRY_VERIFY_WITH_TIMEOUT(sawCancel.load(std::memory_order_acquire), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(!ctrl.exporting(), 15000);
            QCOMPARE(ctrl.exposureEv(), 0.0);
            QVERIFY(ctrl.errorMessage().isEmpty());
        }

        // 4. 内容变更询问框开着时不可用，关闭后恢复。
        ctrl.photoIdentity()->beginOpenDecision(photoB, ctrl.currentPhotoEpoch(), QStringLiteral("fp-lock"));
        QVERIFY(!ctrl.autoAdjust()->canRun());
        ctrl.photoIdentity()->dismissDecisionDialog();
        QVERIFY(ctrl.autoAdjust()->canRun());

        // 5. 处理版本 v1/v2 禁用并给出原因。
        ctrl.setProcessingVersion(2);
        QVERIFY(!ctrl.autoAdjust()->canRun());
        QCOMPARE(ctrl.autoAdjust()->disabledReason(), QStringLiteral("自动调整仅支持处理版本 v3 及以上。"));
        ctrl.setProcessingVersion(1);
        QVERIFY(!ctrl.autoAdjust()->canRun());
        QCOMPARE(ctrl.autoAdjust()->disabledReason(), QStringLiteral("自动调整仅支持处理版本 v3 及以上。"));
        ctrl.setProcessingVersion(5);
        QTRY_VERIFY_WITH_TIMEOUT(!ctrl.busy(), 10000);
        QVERIFY(ctrl.autoAdjust()->canRun());

        // 6. 模拟失败：通过现有 errorMessage 展示“无法自动调整：…”
        ctrl.autoAdjust()->setTestOperation([](const AutoAdjustJob&, const std::shared_ptr<std::atomic<bool>>&) {
            AutoAdjustResult res{};
            res.ok = false;
            res.status = SONY2FUJI_STATUS_PROCESSING_ERROR;
            res.errorDetail = QStringLiteral("simulated failure");
            return res;
        });
        ctrl.autoAdjust()->trigger();
        waitAutoAdjustIdle(ctrl);
        QCOMPARE(ctrl.errorMessage(), QStringLiteral("无法自动调整：simulated failure"));
        QVERIFY(ctrl.autoAdjust()->hasError());
        ctrl.autoAdjust()->setTestOperation({});

        // 7. 真实全黑图片走核心返回 UNSUPPORTED，给出“画面几乎全黑或暂不支持自动调整。”
        openAndSettle(ctrl, blackPng);
        ctrl.autoAdjust()->trigger();
        waitAutoAdjustIdle(ctrl);
        QCOMPARE(ctrl.errorMessage(), QStringLiteral("画面几乎全黑或暂不支持自动调整。"));
        QVERIFY(ctrl.autoAdjust()->hasError());

        SharedEditStore::releaseForDataDir(dataDir);
    }
};

QTEST_MAIN(AutoAdjustTests)
#include "auto_adjust_tests.moc"
