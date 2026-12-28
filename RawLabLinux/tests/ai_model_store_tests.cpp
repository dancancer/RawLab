#include "ai_test_support.h"

#include "Bridge/AiDenoise/AiModelArchive.h"
#include "Bridge/AiDenoise/AiModelStore.h"

#include <QElapsedTimer>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <limits>
#include <optional>

using namespace ai_test;
using rawlab::AiModelErrorCode;
using rawlab::AiModelInstallStage;

namespace {

QString codeName(const rawlab::AiModelResult& result) {
    return result ? QStringLiteral("%1: %2").arg(static_cast<int>(result->code)).arg(result->detail) : QStringLiteral("ok");
}

rawlab::AiModelDownloadOptions loopbackOptions(int timeoutMs = 5000) {
    rawlab::AiModelDownloadOptions options;
    options.allowLoopbackHttp = true;
    options.inactivityTimeoutMs = timeoutMs;
    return options;
}

QStringList storeEntries(const QString& root) {
    return QDir(root).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
}

const auto kIgnoreStage = [](AiModelInstallStage, uint64_t, uint64_t) {};

}  // namespace

#define QCOMPARE_CODE(expression, expected) \
    do { \
        const rawlab::AiModelResult actual_ = (expression); \
        QVERIFY2(actual_ && actual_->code == (expected), qPrintable(codeName(actual_))); \
    } while (false)

class AiModelStoreTests : public QObject {
    Q_OBJECT

private slots:
    void init() {
        dir_.emplace();
        QVERIFY(dir_->isValid());
        root_ = dir_->filePath(QStringLiteral("AI/DualDn"));
    }

    void bundledCatalogResolvesToTheV2OnnxPackage() {
        QString error;
        const auto descriptor = rawlab::bundledAiModelDescriptor(&error);
        QVERIFY2(descriptor, qPrintable(error));
        QSet<QString> onnx;
        QSet<QString> others;
        for (const rawlab::AiModelEntry& entry : descriptor->entries) {
            QVERIFY(!entry.directory);
            const QString path = QString::fromStdString(entry.path);
            (path.endsWith(QStringLiteral(".onnx")) ? onnx : others).insert(path);
        }
        QCOMPARE(onnx, (QSet<QString>{
            QStringLiteral("ansel_coarse_bayer.onnx"), QStringLiteral("ansel_coarse_xtrans.onnx"),
            QStringLiteral("ansel_fine.onnx"), QStringLiteral("blind_rgb.onnx"), QStringLiteral("raw.onnx")
        }));
        QCOMPARE(others, (QSet<QString>{
            QStringLiteral("manifest.json"), QStringLiteral("Ansel-LICENSE.txt"),
            QStringLiteral("DualDn-LICENSE.txt"), QStringLiteral("NAFNet-LICENSE.txt")
        }));
        QCOMPARE(descriptor->url.scheme(), QStringLiteral("https"));
        QVERIFY(descriptor->url.path().endsWith(descriptor->archiveName));

        QFile source(QStringLiteral(RAWLAB_SOURCE_ROOT "/Shared/ai-models/catalog.json"));
        QVERIFY(source.open(QIODevice::ReadOnly));
        const auto fromSource = rawlab::resolveAiModelDescriptor(source.readAll());
        QVERIFY(fromSource);
        QCOMPARE(descriptor->json, fromSource->json);
    }

    void downloadVerifiesAndPublishesThePackage() {
        const ModelPackage package;
        LoopbackServer server({200, package.archive});
        rawlab::AiModelStore store(root_, package.descriptor(server.url()), {}, loopbackOptions());
        QVERIFY(!store.resolve());

        std::vector<AiModelInstallStage> stages;
        uint64_t lastCompleted = 0u;
        const auto result = store.downloadAndInstall(cancelled_, [&](AiModelInstallStage stage, uint64_t done, uint64_t total) {
            if (stages.empty() || stages.back() != stage) stages.push_back(stage);
            if (stage == AiModelInstallStage::Downloading) {
                QVERIFY(done >= lastCompleted);
                QCOMPARE(total, static_cast<uint64_t>(package.archive.size()));
                lastCompleted = done;
            }
        });
        QVERIFY2(!result, qPrintable(codeName(result)));
        QCOMPARE(lastCompleted, static_cast<uint64_t>(package.archive.size()));
        QCOMPARE(stages, (std::vector<AiModelInstallStage>{
            AiModelInstallStage::Downloading, AiModelInstallStage::Verifying, AiModelInstallStage::Installing
        }));

        const auto location = store.resolve();
        QVERIFY(location);
        QCOMPARE(location->source, rawlab::AiModelLocation::Source::Downloaded);
        QCOMPARE(storeEntries(root_), QStringList{sha256(package.member("manifest.json"))});
        QFile model(location->directory + QStringLiteral("/raw.onnx"));
        QVERIFY(model.open(QIODevice::ReadOnly));
        QCOMPARE(model.readAll(), package.member("raw.onnx"));
        // 请求里不带任何能识别用户或照片的信息。
        QVERIFY(!server.lastRequest().contains("Cookie"));
        QVERIFY(!server.lastRequest().contains("Referer"));
    }

    void downloadFailuresLeaveNoFiles_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<int>("bodyKind");  // 0 正确，1 少一个字节，2 多一个字节，3 篡改
        QTest::addColumn<bool>("sendLength");
        QTest::addColumn<int>("expected");
        QTest::newRow("not found") << 404 << 0 << true << int(AiModelErrorCode::HttpStatus);
        QTest::newRow("server error") << 503 << 0 << true << int(AiModelErrorCode::HttpStatus);
        QTest::newRow("partial content is refused") << 206 << 0 << true << int(AiModelErrorCode::HttpStatus);
        QTest::newRow("wrong length header") << 200 << 1 << true << int(AiModelErrorCode::ArchiveSizeMismatch);
        QTest::newRow("short body without length") << 200 << 1 << false << int(AiModelErrorCode::ArchiveSizeMismatch);
        QTest::newRow("long body without length") << 200 << 2 << false << int(AiModelErrorCode::ArchiveSizeMismatch);
        QTest::newRow("tampered body") << 200 << 3 << true << int(AiModelErrorCode::ArchiveDigestMismatch);
    }
    void downloadFailuresLeaveNoFiles() {
        QFETCH(int, status);
        QFETCH(int, bodyKind);
        QFETCH(bool, sendLength);
        QFETCH(int, expected);
        const ModelPackage package;
        QByteArray body = package.archive;
        if (bodyKind == 1) body.chop(1);
        if (bodyKind == 2) body.append('x');
        if (bodyKind == 3) body[body.size() / 2] = static_cast<char>(body[body.size() / 2] ^ 0x5a);
        LoopbackServer server({status, body, {}, sendLength});
        rawlab::AiModelStore store(root_, package.descriptor(server.url()), {}, loopbackOptions());
        const auto result = store.downloadAndInstall(cancelled_, kIgnoreStage);
        QCOMPARE_CODE(result, static_cast<AiModelErrorCode>(expected));
        if (status != 200) QCOMPARE(result->httpStatus, status);
        QVERIFY(!store.resolve());
        QCOMPARE(storeEntries(root_), QStringList());
    }

    void insecureUrlsAreNeverRequested() {
        const ModelPackage package;
        LoopbackServer plain({200, package.archive});
        rawlab::AiModelStore strict(root_, package.descriptor(plain.url()));
        QCOMPARE_CODE(strict.downloadAndInstall(cancelled_, kIgnoreStage), AiModelErrorCode::InsecureUrl);
        QCOMPARE(plain.requests(), 0);

        LoopbackServer redirect({302, {}, "http://example.invalid/test-models.tar.gz"});
        rawlab::AiModelStore redirected(root_, package.descriptor(redirect.url()), {}, loopbackOptions());
        QCOMPARE_CODE(redirected.downloadAndInstall(cancelled_, kIgnoreStage), AiModelErrorCode::InsecureUrl);
        QCOMPARE(redirect.requests(), 1);
        QCOMPARE(storeEntries(root_), QStringList());
    }

    void allowedRedirectIsFollowed() {
        const ModelPackage package;
        LoopbackServer target({200, package.archive});
        LoopbackServer redirect({302, {}, target.url().toLatin1()});
        rawlab::AiModelStore store(root_, package.descriptor(redirect.url()), {}, loopbackOptions());
        const auto result = store.downloadAndInstall(cancelled_, kIgnoreStage);
        QVERIFY2(!result, qPrintable(codeName(result)));
        QVERIFY(store.resolve());
    }

    void cancelStopsAStalledDownload() {
        const ModelPackage package;
        LoopbackServer server({200, package.archive, {}, true, 100});
        rawlab::AiModelStore store(root_, package.descriptor(server.url()), {}, loopbackOptions(60000));
        QTimer::singleShot(200, this, [this] { cancelled_.store(true); });
        QElapsedTimer elapsed;
        elapsed.start();
        QCOMPARE_CODE(store.downloadAndInstall(cancelled_, kIgnoreStage), AiModelErrorCode::Cancelled);
        QVERIFY(elapsed.elapsed() < 5000);
        QCOMPARE(storeEntries(root_), QStringList());
    }

    void stalledAndRefusedConnectionsAreReported() {
        const ModelPackage package;
        LoopbackServer stalled({200, package.archive, {}, true, 100});
        rawlab::AiModelStore slow(root_, package.descriptor(stalled.url()), {}, loopbackOptions(300));
        QCOMPARE_CODE(slow.downloadAndInstall(cancelled_, kIgnoreStage), AiModelErrorCode::NetworkTimeout);

        QTcpServer closed;
        QVERIFY(closed.listen(QHostAddress::LocalHost));
        const QString url = QStringLiteral("http://127.0.0.1:%1/test-models.tar.gz").arg(closed.serverPort());
        closed.close();
        rawlab::AiModelStore refused(root_, package.descriptor(url), {}, loopbackOptions());
        QCOMPARE_CODE(refused.downloadAndInstall(cancelled_, kIgnoreStage), AiModelErrorCode::NetworkUnavailable);
        QCOMPARE(storeEntries(root_), QStringList());
    }

    void importInstallsOnlyTheExpectedArchive() {
        const ModelPackage package;
        const ModelPackage other("other");
        const QString good = dir_->filePath(QStringLiteral("模型 包.tar.gz"));
        const QString wrong = dir_->filePath(QStringLiteral("wrong.tar.gz"));
        QVERIFY(writeFile(good, package.archive));
        QVERIFY(writeFile(wrong, other.archive));
        rawlab::AiModelStore store(root_, package.descriptor());

        const auto rejected = store.importArchive(wrong, cancelled_, kIgnoreStage);
        QVERIFY(rejected);
        QVERIFY(rejected->code == AiModelErrorCode::ArchiveSizeMismatch || rejected->code == AiModelErrorCode::ArchiveDigestMismatch);
        QVERIFY(!store.resolve());

        const auto result = store.importArchive(good, cancelled_, kIgnoreStage);
        QVERIFY2(!result, qPrintable(codeName(result)));
        QVERIFY(store.resolve());
        QVERIFY(QFile::exists(good));
    }

    void unsafeArchivesAreRejected_data() {
        QTest::addColumn<QByteArray>("archive");
        const ModelPackage package;
        const auto replaced = [&package](const TarMember& replacement) {
            auto members = package.members;
            members.back() = replacement;
            return gzip(tarStream(members));
        };
        const auto appended = [&package](const TarMember& extra) {
            auto members = package.members;
            members.insert(members.begin(), extra);
            return gzip(tarStream(members));
        };
        const QByteArray raw = package.member("raw.onnx");
        // 大小与声明一致，只有类型不对；否则只会测到大小检查。
        QTest::newRow("symlink instead of file") << replaced({"raw.onnx", raw, '2', "/etc/passwd"});
        QTest::newRow("hard link instead of file") << replaced({"raw.onnx", raw, '1', "manifest.json"});
        QTest::newRow("character device") << replaced({"raw.onnx", raw, '3'});
        QTest::newRow("block device") << replaced({"raw.onnx", raw, '4'});
        QTest::newRow("directory instead of file") << replaced({"raw.onnx", raw, '5'});
        QTest::newRow("fifo") << replaced({"raw.onnx", raw, '6'});
        QTest::newRow("empty symlink") << replaced({"raw.onnx", {}, '2', "/etc/passwd"});
        QTest::newRow("pax header") << appended({"PaxHeaders/raw.onnx", "20 path=../escaped\n", 'x'});
        QTest::newRow("GNU long name") << appended({"././@LongLink", QByteArray("../escaped\0", 11), 'L'});
        QTest::newRow("parent traversal") << appended({"../escaped", "evil"});
        QTest::newRow("nested traversal") << appended({"a/../../escaped", "evil"});
        QTest::newRow("absolute path") << appended({"/tmp/rawlab-escaped", "evil"});
        QTest::newRow("dot prefix") << replaced({"./raw.onnx", raw});
        QTest::newRow("undeclared file") << appended({"extra.txt", "surprise"});
        QTest::newRow("duplicate file") << appended({"raw.onnx", raw});
        QTest::newRow("declared size too large") << replaced({"raw.onnx", raw, '0', {}, std::numeric_limits<int>::max()});
        QTest::newRow("larger content than declared") << replaced({"raw.onnx", raw + QByteArray(64 * 1024 * 1024, '\0')});
        QTest::newRow("missing file") << gzip(tarStream({package.members.begin(), package.members.end() - 1}));
        QTest::newRow("data after end marker") << gzip(tarStream(package.members) + "trailing");
        QTest::newRow("zero padding bomb") << gzip(tarStream(package.members) + QByteArray(32 * 1024 * 1024, '\0'));
        QTest::newRow("no end marker") << gzip(tarStream(package.members, false));
        QTest::newRow("truncated gzip") << package.archive.left(package.archive.size() / 2);
        QTest::newRow("not gzip") << tarStream(package.members);
        QByteArray badChecksum = tarStream(package.members);
        badChecksum[0] = 'B';
        QTest::newRow("bad header checksum") << gzip(badChecksum);
    }
    void unsafeArchivesAreRejected() {
        QFETCH(QByteArray, archive);
        const QString path = dir_->filePath(QStringLiteral("unsafe.tar.gz"));
        QVERIFY(writeFile(path, archive));
        QVERIFY(QDir().mkpath(root_));
        const QString destination = root_ + QStringLiteral("/out");
        const auto result = rawlab::extractAiModelArchive(path, destination, ModelPackage().descriptor(), cancelled_);
        QCOMPARE_CODE(result, AiModelErrorCode::UnsafeArchive);
        QCOMPARE(storeEntries(root_), QStringList{QStringLiteral("out")});
        QVERIFY(!QFile::exists(dir_->filePath(QStringLiteral("AI/escaped"))));
        QVERIFY(!QFile::exists(QStringLiteral("/tmp/rawlab-escaped")));
        for (const QFileInfo& file : QDir(destination).entryInfoList(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot)) {
            QVERIFY2(file.isFile() && !file.isSymLink(), qPrintable(file.filePath()));
        }
    }

    void extractionObservesCancellation() {
        const ModelPackage package;
        const QString path = dir_->filePath(QStringLiteral("package.tar.gz"));
        QVERIFY(writeFile(path, package.archive));
        cancelled_.store(true);
        QCOMPARE_CODE(rawlab::extractAiModelArchive(path, dir_->filePath(QStringLiteral("out")), package.descriptor(), cancelled_),
                      AiModelErrorCode::Cancelled);
    }

    void memberDigestIsVerifiedBeforePublishing() {
        // 整包摘要与目录一致，但其中一个文件的内容和声明的摘要不同。
        ModelPackage package;
        auto members = package.members;
        members.back().data[10] = 'X';
        package.archive = gzip(tarStream(members));
        const QString path = dir_->filePath(QStringLiteral("member.tar.gz"));
        QVERIFY(writeFile(path, package.archive));
        rawlab::AiModelStore store(root_, package.descriptor());
        QCOMPARE_CODE(store.importArchive(path, cancelled_, kIgnoreStage), AiModelErrorCode::PackageVerificationFailed);
        QCOMPARE(storeEntries(root_), QStringList());
    }

    void damagedInstallIsNotUsedAndCanBeRepaired() {
        const ModelPackage package;
        const QString path = dir_->filePath(QStringLiteral("package.tar.gz"));
        QVERIFY(writeFile(path, package.archive));
        rawlab::AiModelStore store(root_, package.descriptor());
        QVERIFY(!store.importArchive(path, cancelled_, kIgnoreStage));
        const QString installed = store.resolve()->directory;

        QVERIFY(QFile::resize(installed + QStringLiteral("/raw.onnx"), 10));
        QVERIFY(!store.resolve());
        QVERIFY(!store.importArchive(path, cancelled_, kIgnoreStage));
        QVERIFY(store.resolve());
        QCOMPARE(storeEntries(root_).size(), 1);
    }

    void installCleansStaleFilesAndOlderPackages() {
        const ModelPackage older("v1");
        const ModelPackage current("v2");
        const QString olderPath = dir_->filePath(QStringLiteral("older.tar.gz"));
        const QString currentPath = dir_->filePath(QStringLiteral("current.tar.gz"));
        QVERIFY(writeFile(olderPath, older.archive));
        QVERIFY(writeFile(currentPath, current.archive));
        QVERIFY(!rawlab::AiModelStore(root_, older.descriptor()).importArchive(olderPath, cancelled_, kIgnoreStage));
        QVERIFY(writeFile(root_ + QStringLiteral("/.download-stale.part"), "x"));
        QVERIFY(QDir(root_).mkdir(QStringLiteral(".staging-stale")));
        QVERIFY(QDir(root_).mkdir(QStringLiteral("notes")));

        rawlab::AiModelStore store(root_, current.descriptor());
        QVERIFY(!store.resolve());
        QVERIFY(!store.importArchive(currentPath, cancelled_, kIgnoreStage));
        QCOMPARE(storeEntries(root_), (QStringList{sha256(current.member("manifest.json")), QStringLiteral("notes")}));

        QVERIFY(!store.removeDownloaded());
        QVERIFY(!store.resolve());
        QCOMPARE(storeEntries(root_), QStringList{QStringLiteral("notes")});
    }

    void overrideDirectoryWins() {
        const ModelPackage package;
        const rawlab::AiModelStore store(root_, package.descriptor(), dir_->path());
        const auto location = store.resolve();
        QVERIFY(location);
        QCOMPARE(location->source, rawlab::AiModelLocation::Source::Override);
        QCOMPARE(location->directory, dir_->path());
    }

    void insufficientDiskSpaceIsReportedBeforeDownloading() {
        const ModelPackage package;
        LoopbackServer server({200, package.archive});
        rawlab::AiModelDescriptor descriptor = package.descriptor(server.url());
        QJsonObject json = QJsonDocument::fromJson(descriptor.json).object();
        json.insert(QStringLiteral("archiveBytes"), static_cast<qint64>(1) << 60);
        descriptor.json = QJsonDocument(json).toJson();
        rawlab::AiModelStore store(root_, descriptor, {}, loopbackOptions());
        const auto result = store.downloadAndInstall(cancelled_, kIgnoreStage);
        QCOMPARE_CODE(result, AiModelErrorCode::InsufficientDiskSpace);
        QVERIFY(result->requiredBytes > (uint64_t{1} << 60));
        QCOMPARE(server.requests(), 0);
    }

    void cleanup() { cancelled_.store(false); }

private:
    std::optional<QTemporaryDir> dir_;
    QString root_;
    std::atomic<bool> cancelled_{false};
};

QTEST_GUILESS_MAIN(AiModelStoreTests)
#include "ai_model_store_tests.moc"
