#include <QtTest/QtTest>

#include "Tether/CameraTetherSession.h"
#include "Tether/GphotoUsbTransport.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>

using namespace rawlab;

namespace {

QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void writeFile(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

}  // namespace

// 真实的 GphotoUsbTransport、真实的 libgphoto2 与 ptp2 驱动，只有 USB 线另一端是 vusb 模拟的 Nikon D750。
class VirtualCameraTests : public QObject {
    Q_OBJECT

private slots:
    void shootsAndImportsThroughTheRealDriver() {
        QTemporaryDir card, home, imports;
        // libgphoto2 会写 ~/.gphoto/settings，不碰测试者自己的。
        qputenv("HOME", home.path().toUtf8());
        QImage image(320, 240, QImage::Format_RGB32);
        image.fill(Qt::darkCyan);
        QByteArray jpeg;
        QBuffer buffer(&jpeg);
        QVERIFY(image.save(&buffer, "JPEG"));
        QByteArray raw(5 << 20, '\0');
        for (qsizetype i = 0; i < raw.size(); ++i) raw[i] = static_cast<char>(i * 31 >> 7);
        // vusb 只认得 DNG 这一种 RAW 后缀，其余后缀报成未知类型，ptp2 会拒绝下载。
        const QString rawPath = card.filePath(QStringLiteral("DCIM/100NIKON/DSC_0001.DNG"));
        const QString jpegPath = card.filePath(QStringLiteral("DCIM/100NIKON/DSC_0002.JPG"));
        writeFile(rawPath, raw);
        writeFile(jpegPath, jpeg);
        qputenv("VCAMERADIR", card.path().toUtf8());

        QVector<CameraPort> cameras;
        QVector<CardPhoto> listing;
        QVector<ImportedOriginal> imported;
        QVector<CameraError> errors, shutters;
        QVector<CameraImportSummary> summaries;
        CameraTetherSession session(
            std::make_unique<GphotoUsbTransport>(QByteArrayLiteral(RAWLAB_VIRTUAL_GPHOTO2)),
            CameraImportStore::Locations{imports.filePath(QStringLiteral("originals")), imports.filePath(QStringLiteral("data"))});
        connect(&session, &CameraTetherSession::camerasFound, this, [&](const QVector<CameraPort>& found) { cameras = found; });
        connect(&session, &CameraTetherSession::cardListed, this, [&](const QVector<CardPhoto>& photos) { listing = photos; });
        connect(&session, &CameraTetherSession::photoImported, this, [&](const ImportedOriginal& original) { imported.push_back(original); });
        connect(&session, &CameraTetherSession::operationFailed, this, [&](const CameraError& error) { errors.push_back(error); });
        connect(&session, &CameraTetherSession::photoFailed, this, [&](const QString&, const CameraError& error) { errors.push_back(error); });
        connect(&session, &CameraTetherSession::shutterFinished, this, [&](const CameraError& error) { shutters.push_back(error); });
        connect(&session, &CameraTetherSession::importFinished, this, [&](const CameraImportSummary& summary) { summaries.push_back(summary); });
        const auto lastError = [&] { return errors.isEmpty() ? QByteArray() : errors.last().detail.toUtf8(); };

        session.scanCameras();
        QTRY_COMPARE(cameras.size(), 1);
        QVERIFY(cameras[0].model.contains(QStringLiteral("D750")));
        session.connectCamera(cameras[0]);
        QTRY_VERIFY2(session.status().phase == CameraPhase::Ready, lastError().constData());
        const CameraInfo camera = session.status().camera;
        qInfo("%s / %s", qPrintable(camera.manufacturer), qPrintable(camera.model));
        QVERIFY(camera.canPressShutter);
        QVERIFY(!camera.serial.isEmpty());

        // 驱动声明 D750 支持取景，但虚拟相机没有实现它。取景自己停下并说明原因，不影响拍摄。
        QVERIFY(camera.canPreview);
        QSignalSpy stopped(&session, &CameraTetherSession::liveViewStopped);
        session.setLiveView(true);
        QTRY_COMPARE_WITH_TIMEOUT(stopped.size(), 1, 15000);
        qInfo("live view: %s", qPrintable(stopped[0][0].value<CameraError>().detail));
        QVERIFY(!session.status().liveView);
        QCOMPARE(session.status().phase, CameraPhase::Ready);

        session.pressShutter();
        QTRY_COMPARE(shutters.size(), 1);
        QVERIFY2(!shutters[0], qPrintable(shutters[0].detail));
        QTRY_COMPARE(imported.size(), 1);
        QVERIFY(!imported[0].fromCameraMemory);
        QVERIFY(imported[0].cameraName.startsWith(QStringLiteral("GPH_")));
        QCOMPARE(readFile(imported[0].path), jpeg);

        session.listCard();
        QTRY_COMPARE(listing.size(), 3);
        session.importFromCard(listing);
        QTRY_COMPARE(summaries.size(), 1);
        QVERIFY2(errors.isEmpty(), lastError().constData());
        // 虚拟相机把已有的 JPEG 当作新拍的照片送出，内容相同的三份里只存一份。
        QCOMPARE(summaries[0].imported, 1);
        QCOMPARE(summaries[0].reused, 2);
        const auto rawOriginal = std::find_if(imported.begin(), imported.end(), [](const ImportedOriginal& original) {
            return original.cameraName == QStringLiteral("DSC_0001.DNG");
        });
        QVERIFY(rawOriginal != imported.end());
        QCOMPARE(readFile(rawOriginal->path), raw);
        QCOMPARE(readFile(rawPath), raw);
        QCOMPARE(readFile(jpegPath), jpeg);

        session.disconnectCamera();
        QTRY_COMPARE(session.status().phase, CameraPhase::Idle);
        session.connectCamera(cameras[0]);
        QTRY_COMPARE(session.status().phase, CameraPhase::Ready);
        // 重新连接后虚拟相机忘掉了刚才“拍”的那张，只剩真实存在的两个文件。
        session.listCard();
        QTRY_COMPARE(listing.size(), 2);
        session.importFromCard(listing);
        QTRY_COMPARE(summaries.size(), 2);
        QVERIFY2(errors.isEmpty(), lastError().constData());
        QCOMPARE(summaries[1].reused, 2);

        // 快门一按下就退出：驱动约 100 毫秒后才报告照片，也要收下。
        const qsizetype before = imported.size();
        connect(&session, &CameraTetherSession::statusChanged, this, [&session] {
            if (session.status().phase == CameraPhase::Capturing) session.shutdown();
        });
        session.pressShutter();
        QTRY_COMPARE(session.status().phase, CameraPhase::Closed);
        QTRY_COMPARE(shutters.size(), 2);
        QVERIFY2(!shutters[1], qPrintable(shutters[1].detail));
        QTRY_COMPARE(imported.size(), before + 1);
    }
};

QTEST_GUILESS_MAIN(VirtualCameraTests)
#include "virtual_camera_tests.moc"
