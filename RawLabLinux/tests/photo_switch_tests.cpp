#include "Bridge/DevelopController.h"

#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

using namespace rawlab;

// 上一张还在解码时换到下一张：取消必须等核心库的线程都停手，否则它们会写到已经释放的内存里。
class PhotoSwitchTests : public QObject {
    Q_OBJECT

private slots:
    void switchingWhileThePreviousPhotoIsStillDecoding() {
        QTemporaryDir dir;
        qputenv("RAWLAB_DATA_DIR", dir.filePath(QStringLiteral("rawlab")).toUtf8());
        const QString fixture = QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/bayer-demosaic.dng");
        const QStringList photos{dir.filePath(QStringLiteral("one.dng")), dir.filePath(QStringLiteral("two.dng"))};
        for (const QString& photo : photos) QVERIFY(QFile::copy(fixture, photo));

        DevelopController controller;
        controller.setGpuMode(SONY2FUJI_GPU_OFF);
        // 间隔从 0 到 22 毫秒，让取消落在解码的不同阶段。
        for (int i = 0; i < 40; ++i) {
            controller.openFile(photos[i % 2]);
            QTest::qWait(i % 23);
        }
        QTRY_VERIFY_WITH_TIMEOUT(controller.hasPhoto() && !controller.busy(), 20000);
        QCOMPARE(controller.currentPath(), photos[1]);
        QVERIFY2(controller.errorMessage().isEmpty(), qPrintable(controller.errorMessage()));
    }
};

QTEST_MAIN(PhotoSwitchTests)
#include "photo_switch_tests.moc"
