#include "Bridge/DevelopController.h"
#include "Bridge/Workflow/WorkflowController.h"
#include "Workspace/PhotoFileIdentity.h"
#include "Workspace/PhotoMarkStore.h"
#include "Workspace/WorkspaceFolderModel.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <optional>
#include <thread>

using namespace rawlab;

namespace {

void writeFile(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(bytes), bytes.size());
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("<unreadable>");
}

QByteArray xmp(const QByteArray& attributes) {
    return "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
           "<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\""
           " xmlns:rawlab=\"https://rawlab.xyz/ns/xmp/1.0/\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" " +
           attributes + "/></rdf:RDF></x:xmpmeta>\n";
}

void setAge(const QString& path, int secondsFromNow) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadWrite));
    QVERIFY(file.setFileTime(QDateTime::currentDateTime().addSecs(secondsFromNow), QFileDevice::FileModificationTime));
}

// 名字、时间和内容都算：不建新文件，也不改旧文件。
QStringList listing(const QString& dir) {
    QStringList out;
    for (const QFileInfo& info : QDir(dir).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name)) {
        out << QStringLiteral("%1 %2 %3").arg(info.fileName()).arg(info.lastModified().toMSecsSinceEpoch())
                   .arg(QString::fromLatin1(QCryptographicHash::hash(readFile(info.filePath()), QCryptographicHash::Md5).toHex()));
    }
    return out;
}

}  // namespace

#define COMPARE_MARKS(photo, expectedRating, expectedFlag, expectedColor)          \
    do {                                                                           \
        const PhotoCullMetadata found = marks(photo);                              \
        QCOMPARE(found.rating, expectedRating);                                    \
        QCOMPARE(found.pickFlag, expectedFlag);                                    \
        QCOMPARE(found.colorLabel, QString::fromLatin1(expectedColor));            \
    } while (false)

class PhotoMarksTests : public QObject {
    Q_OBJECT

private slots:
    void init() {
        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
        data_.emplace();
        photos_.emplace();
        QVERIFY(data_->isValid() && photos_->isValid());
        qputenv("RAWLAB_DATA_DIR", data_->path().toUtf8());
        store_.emplace();
        store_->setDataDir(data_->path());
    }

    void cleanup() {
        store_.reset();
        photos_.reset();
        data_.reset();
        qunsetenv("RAWLAB_DATA_DIR");
        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
    }

    void photoFolderStaysUntouchedByDefault() {
        const QString first = png("a.png"), second = png("b.png");
        writeFile(photos_->filePath(QStringLiteral("b.xmp")), xmp("xmp:Rating=\"2\" dc:format=\"keep\""));
        const QStringList before = listing(photos_->path());
        {
            DevelopController controller;
            open(controller);
            WorkflowController& workflow = *controller.workflow();
            QVERIFY(!workflow.marksWriteXmp());
            workflow.selectAllVisible();
            QVERIFY(workflow.setRating(4, true));
            QVERIFY(workflow.toggleColorLabel(QStringLiteral("green"), true));
            QVERIFY(workflow.toggleRejectFlag(true));
            QVERIFY(workflow.clearPickFlag(true));
            QVERIFY(workflow.togglePickFlag(true));
            workflow.selectPhotoSingle(second);
            QVERIFY(workflow.setRating(0, true));
        }
        QCOMPARE(listing(photos_->path()), before);

        // 重新打开程序后标记还在；b 的旧 .xmp 里还有两星，但清掉的星级不能又冒出来。
        DevelopController reopened;
        open(reopened);
        const QVariantList rows = reopened.folderPhotos();
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("rating")).toInt(), 4);
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("pickFlag")).toInt(), 1);
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("colorLabel")).toString(), QStringLiteral("green"));
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("rating")).toInt(), 0);
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("hasSidecar")).toBool(), true);
        QCOMPARE(listing(photos_->path()), before);
        Q_UNUSED(first)
    }

    void newerSideWins() {
        const QString photo = raw("a.arw"), sidecar = photos_->filePath(QStringLiteral("a.xmp"));
        writeFile(sidecar, xmp("xmp:Rating=\"2\" xmp:Label=\"Red\" rawlab:PickFlag=\"1\""));
        setAge(sidecar, -60);
        COMPARE_MARKS(photo, 2, 1, "red");

        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m.rating = 5; }));
        COMPARE_MARKS(photo, 5, 1, "red");
        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m = {}; }));
        COMPARE_MARKS(photo, 0, 0, "");

        // 别的软件后来又改了：它写了的项以它为准，包括写成 0；没写的项保留。
        writeFile(sidecar, xmp("xmp:Rating=\"3\""));
        setAge(sidecar, 60);
        COMPARE_MARKS(photo, 3, 0, "");
        // 时间在未来的 .xmp 也挡不住新标记。
        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m = {4, -1, QStringLiteral("blue")}; }));
        COMPARE_MARKS(photo, 4, -1, "blue");

        setAge(sidecar, 120);
        COMPARE_MARKS(photo, 3, 0, "blue");
        writeFile(sidecar, xmp("xmp:Rating=\"0\" xmp:Label=\"\""));
        setAge(sidecar, 120);
        COMPARE_MARKS(photo, 0, 0, "");
        // 认不出的标签和损坏的文件不能把标记清掉。
        writeFile(sidecar, xmp("xmp:Label=\"To print\""));
        setAge(sidecar, 120);
        COMPARE_MARKS(photo, 4, -1, "blue");
        writeFile(sidecar, "<x:xmpmeta><rdf:RDF><rdf:Description xmp:Rating=\"1\"");
        setAge(sidecar, 120);
        COMPARE_MARKS(photo, 4, -1, "blue");
    }

    // 别的软件用 Rating=-1 表示淘汰，取消淘汰就是写回 0 星以上；它没有“留用”的写法，所以留用不受影响。
    void newerRatingUndoesRejectButNotPick() {
        const QString photo = raw("a.arw"), sidecar = photos_->filePath(QStringLiteral("a.xmp"));
        writeFile(sidecar, xmp("xmp:Rating=\"-1\""));
        setAge(sidecar, -60);
        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m.colorLabel = QStringLiteral("red"); }));
        COMPARE_MARKS(photo, 0, -1, "red");
        writeFile(sidecar, xmp("xmp:Rating=\"3\""));
        setAge(sidecar, 60);
        COMPARE_MARKS(photo, 3, 0, "red");

        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m.pickFlag = 1; }));
        writeFile(sidecar, xmp("xmp:Rating=\"0\""));
        setAge(sidecar, 120);
        COMPARE_MARKS(photo, 0, 1, "red");
        writeFile(sidecar, xmp("xmp:Rating=\"-1\""));
        setAge(sidecar, 120);
        COMPARE_MARKS(photo, 0, -1, "red");
    }

    // a.arw 和转出的 a.dng 共用 a.xmp，各自的标记不能互相盖掉。
    void rawFilesSharingOneXmpKeepTheirOwnMarks() {
        const QString arw = raw("a.arw"), dng = raw("a.dng"), sidecar = photos_->filePath(QStringLiteral("a.xmp"));
        writeFile(sidecar, xmp("xmp:Rating=\"2\""));
        setAge(sidecar, -60);
        QVERIFY(set(arw, [](PhotoCullMetadata& m) { m.rating = 1; }));
        QVERIFY(set(dng, [](PhotoCullMetadata& m) { m.rating = 5; }));
        QVERIFY(store_->setWritesXmp(true));
        QVERIFY(set(arw, [](PhotoCullMetadata& m) { m.pickFlag = 1; }));
        QCOMPARE(XmpSidecarMetadata::readSidecar(arw).rating, 1);
        COMPARE_MARKS(arw, 1, 1, "");
        COMPARE_MARKS(dng, 5, 0, "");

        // 别的软件之后的修改仍然对两张都有效，再给两张一起做标记也不会丢。
        writeFile(sidecar, xmp("xmp:Rating=\"4\""));
        setAge(sidecar, 60);
        QString error;
        QCOMPARE(store_->update({arw, dng}, [](PhotoCullMetadata& m) { m.colorLabel = QStringLiteral("red"); }, error).size(), 2);
        QCOMPARE(error, QString());
        COMPARE_MARKS(arw, 4, 1, "red");
        COMPARE_MARKS(dng, 4, 0, "red");
    }

    void twoWritersKeepEachOthersMarks() {
        const QString photo = raw("a.arw");
        WorkspaceFolderModel one, two;
        for (WorkspaceFolderModel* model : {&one, &two}) QVERIFY(model->selectFolder(photos_->path()));
        QString error;
        QVERIFY(one.changePhotoMarks({photo}, [](PhotoCullMetadata& m) { m.rating = 3; }, error));
        // 第二个窗口的列表还是旧的，只能改自己动的那一项。
        QCOMPARE(two.photoCullMetadata(photo).rating, 0);
        QVERIFY(two.changePhotoMarks({photo}, [](PhotoCullMetadata& m) { m.colorLabel = QStringLiteral("red"); }, error));
        QCOMPARE(error, QString());
        COMPARE_MARKS(photo, 3, 0, "red");
        QCOMPARE(two.photoCullMetadata(photo).rating, 3);

        constexpr int kPhotos = 40;
        QStringList names;
        for (int i = 0; i < kPhotos; ++i) names << raw(QStringLiteral("many-%1.arw").arg(i));
        const auto writer = [&](int start) {
            PhotoMarkStore own;
            own.setDataDir(data_->path());
            for (int i = start; i < kPhotos; i += 2) {
                QString ignored;
                (void)own.update({names.at(i)}, [i](PhotoCullMetadata& m) { m.rating = 1 + i % 5; }, ignored);
            }
        };
        std::thread even(writer, 0), odd(writer, 1);
        even.join();
        odd.join();
        for (int i = 0; i < kPhotos; ++i) COMPARE_MARKS(names.at(i), 1 + i % 5, 0, "");
    }

    void unknownFieldsSurvive() {
        const QString photo = raw("a.arw");
        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m.rating = 3; }));
        const QString file = marksFile();
        QJsonObject root = QJsonDocument::fromJson(readFile(file)).object();
        QJsonObject all = root.value(QStringLiteral("marks")).toObject();
        const QString key = all.constBegin().key();
        QJsonObject record = all.value(key).toObject();
        record.insert(QStringLiteral("futureField"), 7);
        all.insert(key, record);
        all.insert(QStringLiteral("/gone/b.arw"), QJsonObject{{QStringLiteral("rating"), 5}});
        root.insert(QStringLiteral("marks"), all);
        root.insert(QStringLiteral("futureRoot"), QStringLiteral("keep"));
        writeFile(file, QJsonDocument(root).toJson());

        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m.pickFlag = 1; }));
        COMPARE_MARKS(photo, 3, 1, "");
        root = QJsonDocument::fromJson(readFile(file)).object();
        QCOMPARE(root.value(QStringLiteral("futureRoot")).toString(), QStringLiteral("keep"));
        all = root.value(QStringLiteral("marks")).toObject();
        QCOMPARE(all.value(key).toObject().value(QStringLiteral("futureField")).toInt(), 7);
        QCOMPARE(all.value(QStringLiteral("/gone/b.arw")).toObject().value(QStringLiteral("rating")).toInt(), 5);
    }

    void brokenFileIsKeptAndReported_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::newRow("cut off") << QByteArray("{\"version\":1,\"marks\":{\"/a\":{\"rating\":5");
        QTest::newRow("wrong shape") << QByteArray("{\"version\":1,\"marks\":[1,2]}");
        QTest::newRow("empty") << QByteArray();
    }
    void brokenFileIsKeptAndReported() {
        QFETCH(QByteArray, content);
        const QString photo = png("a.png");
        writeFile(photos_->filePath(QStringLiteral("a.xmp")), xmp("xmp:Rating=\"2\""));
        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m.rating = 3; }));
        const QString file = marksFile();
        writeFile(file, content);
        COMPARE_MARKS(photo, 2, 0, "");  // 读不出来时退回 .xmp

        DevelopController controller;
        open(controller);
        QVERIFY(!controller.workflow()->setRating(5));
        QCOMPARE(controller.workflow()->currentPhotoRating(), 2);
        QVERIFY2(controller.saveStatusText().contains(QFileInfo(file).fileName()), qPrintable(controller.saveStatusText()));
        QCOMPARE(readFile(file), content);

        QVERIFY(QFile::remove(file));
        QVERIFY(controller.workflow()->setRating(5));
        QCOMPARE(controller.saveStatusText(), QString());
    }

    void unwritableDataFolderIsReported() {
        const QString photo = png("a.png");
        DevelopController controller;
        open(controller);
        writeFile(data_->filePath(QStringLiteral("Marks")), "not a folder");
        QVERIFY(!controller.workflow()->setRating(5));
        QCOMPARE(controller.workflow()->currentPhotoRating(), 0);
        QVERIFY(!controller.saveStatusText().isEmpty());
        controller.workflow()->setMarksWriteXmp(true);
        QVERIFY(!controller.workflow()->marksWriteXmp());
        Q_UNUSED(photo)
    }

    void switchWritesOnlyLaterMarks() {
        const QString first = raw("a.arw"), second = raw("b.arw");
        const QString firstXmp = photos_->filePath(QStringLiteral("a.xmp")), secondXmp = photos_->filePath(QStringLiteral("b.xmp"));
        QVERIFY(!store_->writesXmp());
        QVERIFY(set(first, [](PhotoCullMetadata& m) { m.rating = 3; }));
        QVERIFY(store_->setWritesXmp(true));
        PhotoMarkStore restarted;
        restarted.setDataDir(data_->path());
        QVERIFY(restarted.writesXmp());
        QVERIFY(!QFileInfo::exists(firstXmp));

        writeFile(secondXmp, xmp("dc:format=\"keep\" xmp:Rating=\"1\""));
        QVERIFY(set(second, [](PhotoCullMetadata& m) { m.rating = 4; }));
        QVERIFY(!QFileInfo::exists(firstXmp));
        QVERIFY(readFile(secondXmp).contains("dc:format=\"keep\""));
        QCOMPARE(XmpSidecarMetadata::readSidecar(second).rating, 4);
        COMPARE_MARKS(second, 4, 0, "");
        QVERIFY(set(second, [](PhotoCullMetadata& m) { m.rating = 0; }));
        QCOMPARE(XmpSidecarMetadata::readSidecar(second).rating, 0);
        COMPARE_MARKS(second, 0, 0, "");

        // .xmp 写不进去：标记仍然保存，但要告诉用户。
        writeFile(secondXmp, "<broken");
        QString error;
        QCOMPARE(store_->update({second}, [](PhotoCullMetadata& m) { m.rating = 5; }, error).size(), 1);
        QVERIFY(error.contains(QStringLiteral(".xmp")));
        QCOMPARE(readFile(secondXmp), QByteArray("<broken"));
        COMPARE_MARKS(second, 5, 0, "");

        QVERIFY(store_->setWritesXmp(false));
        QVERIFY(set(first, [](PhotoCullMetadata& m) { m.rating = 1; }));
        QVERIFY(!QFileInfo::exists(firstXmp));
    }

    void marksFollowThePhotoLikeEdits() {
        QTemporaryDir other;
        const QString photo = raw("a.arw"), alias = other.filePath(QStringLiteral("alias.arw"));
        QVERIFY(QFile::link(photo, alias));
        QVERIFY(set(alias, [](PhotoCullMetadata& m) { m.rating = 3; }));
        COMPARE_MARKS(photo, 3, 0, "");

        // 同一路径换成了另一张照片：旧标记不属于它。
        QVERIFY(QFile::remove(photo));
        writeFile(photo, "a different and longer photo");
        COMPARE_MARKS(photo, 0, 0, "");
        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m.pickFlag = 1; }));
        COMPARE_MARKS(photo, 0, 1, "");
    }

    // 存储卡重新插上、照片从备份恢复后，文件号会变，其他都一样。
    void marksSurviveANewFileNumber() {
        const QString photo = raw("a.arw"), copy = photos_->filePath(QStringLiteral("copy"));
        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m = {5, 0, QStringLiteral("green")}; }));
        const quint64 oldNumber = readPosixFileIdentity(photo).fileNumber;
        QVERIFY(QFile::copy(photo, copy));
        QFile file(copy);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(QFileInfo(photo).lastModified(), QFileDevice::FileModificationTime));
        file.close();
        QVERIFY(QFile::remove(photo) && QFile::rename(copy, photo));
        QVERIFY(readPosixFileIdentity(photo).fileNumber != oldNumber);

        COMPARE_MARKS(photo, 5, 0, "green");
        QVERIFY(set(photo, [](PhotoCullMetadata& m) { m.pickFlag = 1; }));
        COMPARE_MARKS(photo, 5, 1, "green");
    }

    // 查同名照片要列目录。以前每张照片列一次，两千张要十几秒；现在 RAW 不用列，其余整批只列一次。
    void folderScanListsTheFolderOnce() {
        QStringList raws, jpegs;
        for (int i = 0; i < 20; ++i) {
            raws << raw(QStringLiteral("r%1.arw").arg(i));
            writeFile(photos_->filePath(QStringLiteral("r%1.xmp").arg(i)), xmp("xmp:Rating=\"1\""));
            jpegs << raw(QStringLiteral("j%1.jpg").arg(i));
        }
        PhotoMarkStore::ReadCache cache;
        for (const QString& photo : raws) QCOMPARE(store_->read(photo, photo, cache).cull.rating, 1);
        for (const QString& photo : jpegs) QVERIFY(!store_->read(photo, photo, cache).hasSidecar);
        QCOMPARE(cache.siblings.size(), 0);
        QCOMPARE(cache.folders.size(), 1);

        for (int i = 0; i < 20; ++i) writeFile(photos_->filePath(QStringLiteral("j%1.xmp").arg(i)), xmp("xmp:Rating=\"2\""));
        raw("j0.arw");  // j0.xmp 归 RAW，不归 JPEG
        for (int i = 0; i < 20; ++i) QCOMPARE(store_->read(jpegs.at(i), jpegs.at(i), cache).cull.rating, i == 0 ? 0 : 2);
        QCOMPARE(cache.siblings.size(), 1);
    }

    void menuSwitch_data() {
        QTest::addColumn<QString>("locale");
        for (const char* name : {"zh_CN", "en_US", "de_DE", "fr_FR", "ja_JP", "es_ES"}) QTest::newRow(name) << QString::fromLatin1(name);
    }
    // 设置 RAWLAB_MARKS_SCREENSHOT_DIR 时顺带保存截图供人工查看。
    void menuSwitch() {
        QFETCH(QString, locale);
        QLocale::setDefault(QLocale(locale));
        png("a.png");
        QList<QQmlError> warnings;
        QQmlApplicationEngine engine;
        connect(&engine, &QQmlApplicationEngine::warnings, this, [&](const QList<QQmlError>& list) { warnings += list; });
        engine.loadFromModule("RawLabLinux", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window);
        auto* controller = window->property("controller").value<DevelopController*>();
        open(*controller);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto* entry = window->findChild<QQuickItem*>(QStringLiteral("marksWriteXmpMenuItem"));
        QVERIFY(entry);
        QObject* menu = entry->property("menu").value<QObject*>();
        QVERIFY(menu);
        for (const bool on : {false, true}) {
            QVERIFY(QMetaObject::invokeMethod(menu, "open"));
            QTRY_VERIFY(menu->property("opened").toBool());
            QCOMPARE(entry->property("checkedState").toBool(), on);
            for (int i = 0; i < menu->property("count").toInt(); ++i) {
                QQuickItem* row = nullptr;
                QVERIFY(QMetaObject::invokeMethod(menu, "itemAt", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, i)));
                for (const QQuickItem* text : row->property("contentItem").value<QQuickItem*>()->childItems()) {
                    QVERIFY2(!text->property("truncated").toBool(), qPrintable(text->property("text").toString()));
                }
            }
            const QString shots = qEnvironmentVariable("RAWLAB_MARKS_SCREENSHOT_DIR");
            if (!shots.isEmpty()) {
                QTest::qWait(300);
                QVERIFY(window->grabWindow().save(QStringLiteral("%1/switch-%2-%3.png").arg(shots, on ? "on" : "off", locale.left(2))));
            }
            QTest::mouseClick(window, Qt::LeftButton, {}, entry->mapToScene(QPointF(entry->width() / 2, entry->height() / 2)).toPoint());
            QTRY_VERIFY(!menu->property("visible").toBool());
            QCOMPARE(controller->workflow()->marksWriteXmp(), !on);
        }
        QVERIFY2(warnings.isEmpty(), warnings.isEmpty() ? "" : qPrintable(warnings.first().toString()));
    }

private:
    QString raw(const QString& name) {
        const QString path = photos_->filePath(name);
        writeFile(path, "photo " + name.toUtf8());
        return path;
    }
    QString raw(const char* name) { return raw(QString::fromLatin1(name)); }
    QString png(const char* name) {
        const QString path = photos_->filePath(QString::fromLatin1(name));
        QImage image(160, 120, QImage::Format_RGB32);
        image.fill(QColor(120, 90, 70));
        image.save(path, "PNG");
        return path;
    }

    void open(DevelopController& controller) {
        controller.setGpuMode(SONY2FUJI_GPU_OFF);
        controller.setPreviewLongEdge(256);
        controller.openDirectory(photos_->path());
        QTRY_VERIFY_WITH_TIMEOUT(controller.settledEpoch() > 0u, 15000);
    }

    PhotoCullMetadata marks(const QString& photo) {
        PhotoMarkStore::ReadCache cache;
        return store_->read(photo, WorkspaceFolderModel::canonicalizePath(photo), cache).cull;
    }
    bool set(const QString& photo, const std::function<void(PhotoCullMetadata&)>& change) {
        QString error;
        return store_->update({photo}, change, error).size() == 1 && error.isEmpty();
    }
    QString marksFile() {
        const QFileInfoList files = QDir(data_->filePath(QStringLiteral("Marks"))).entryInfoList({QStringLiteral("*.json")}, QDir::Files);
        return files.size() == 1 ? files.constFirst().filePath() : QString();
    }

    std::optional<QTemporaryDir> data_;
    std::optional<QTemporaryDir> photos_;
    std::optional<PhotoMarkStore> store_;
};

QTEST_MAIN(PhotoMarksTests)
#include "photo_marks_tests.moc"
