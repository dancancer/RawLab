#include "../ai_test_support.h"

#include "Bridge/SubjectMask/SubjectMaskModels.h"

#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

using namespace ai_test;
using rawlab::AiModelErrorCode;
using rawlab::AiModelInstallStage;
using rawlab::SubjectMaskLevel;
using rawlab::SubjectMaskModels;

namespace {

constexpr const char* kKeys[] = {"subject-mask-webgpu-512", "subject-mask-webgpu-768", "subject-mask-webgpu-1024"};
constexpr qsizetype kPart = 100;
const auto kIgnoreStage = [](AiModelInstallStage, uint64_t, uint64_t) {};

rawlab::AiModelDownloadOptions loopbackOptions() {
    rawlab::AiModelDownloadOptions options;
    options.allowLoopbackHttp = true;
    options.inactivityTimeoutMs = 5000;
    return options;
}

QStringList entries(const QString& directory) {
    return QDir(directory).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
}

}  // namespace

#define QCOMPARE_CODE(expression, expected) \
    do { \
        const rawlab::AiModelResult actual_ = (expression); \
        QVERIFY2(actual_ && actual_->code == (expected), qPrintable(actual_ ? actual_->detail : QStringLiteral("ok"))); \
    } while (false)

class SubjectMaskModelsTests : public QObject {
    Q_OBJECT

private slots:
    void init() {
        dir_.emplace();
        QVERIFY(dir_->isValid());
        root_ = dir_->filePath(QStringLiteral("AI/SubjectMask"));
        cancelled_.store(false);
    }

    void eachLevelHasItsOwnPackageInTheCatalog() {
        const auto descriptors = SubjectMaskModels::bundledDescriptors();
        const SubjectMaskModels models(root_, descriptors);
        for (size_t i = 0u; i < descriptors.size(); ++i) {
            QCOMPARE(sony2fuji_subject_mask_catalog_key(static_cast<sony2fuji_subject_level>(i)), kKeys[i]);
            QVERIFY(descriptors[i]);
            QVERIFY(descriptors[i]->archiveName.contains(QString::fromLatin1(kKeys[i])));
            QCOMPARE(models.downloadBytes(static_cast<SubjectMaskLevel>(i)), descriptors[i]->archiveBytes);
            QStringList files;
            for (const auto& entry : descriptors[i]->entries) files.append(QString::fromStdString(entry.path));
            files.sort();
            QCOMPARE(files, (QStringList{QStringLiteral("BiRefNet-LICENSE.txt"), QStringLiteral("BiRefNet-NOTICE.txt"),
                                         QStringLiteral("manifest.json"), QStringLiteral("model.onnx")}));
        }
    }

    void levelsAreInstalledAndRemovedTogether() {
        LoopbackServer fast({200, package(0).archive});
        LoopbackServer fine({200, package(2).archive});
        SubjectMaskModels models(root_, {package(0).descriptor(fast.url()), std::nullopt, package(2).descriptor(fine.url())}, loopbackOptions());
        QCOMPARE(models.usedBytes(), uint64_t{0});
        QVERIFY(!models.download(SubjectMaskLevel::Fine, cancelled_, kIgnoreStage));
        auto directories = models.directories();
        QVERIFY(directories[0].empty() && directories[1].empty());
        QVERIFY(QFile::exists(QString::fromStdString(directories[2]) + QStringLiteral("/model.onnx")));
        QVERIFY(!models.download(SubjectMaskLevel::Fast, cancelled_, kIgnoreStage));
        directories = models.directories();
        QVERIFY(!directories[0].empty() && directories[0] != directories[2]);
        QCOMPARE(models.usedBytes(), package(0).descriptor().unpackedBytes + package(2).descriptor().unpackedBytes);
        QCOMPARE(entries(root_), (QStringList{QString::fromLatin1(kKeys[2]), QString::fromLatin1(kKeys[0])}));

        QVERIFY(!models.remove());
        QCOMPARE(models.usedBytes(), uint64_t{0});
        QVERIFY(models.directories()[0].empty() && models.directories()[2].empty());
    }

    // 三种中断：用户取消、连接断开、服务器中途报错。都从停下的地方接着下。
    void interruptedDownloadContinues_data() {
        QTest::addColumn<int>("how");
        QTest::newRow("cancelled") << 0;
        QTest::newRow("connection lost") << 1;
        QTest::newRow("server error in between") << 2;
    }
    void interruptedDownloadContinues() {
        QFETCH(int, how);
        const QByteArray archive = package(2).archive;
        const qsizetype half = archive.size() / 2;
        interrupt(how == 1, half);
        QCOMPARE(entries(levelRoot()), QStringList{partialName()});
        QCOMPARE(QFileInfo(partial()).size(), half);
        if (how == 2) {
            LoopbackServer broken({503, {}});
            SubjectMaskModels models = fineOnly(broken.url());
            QCOMPARE_CODE(models.download(SubjectMaskLevel::Fine, cancelled_, kIgnoreStage), AiModelErrorCode::HttpStatus);
            QCOMPARE(QFileInfo(partial()).size(), half);
        }

        LoopbackServer server({200, archive, {}, true, -1, false, true});
        LoopbackServer redirect({302, {}, server.url().toLatin1()});  // GitHub 的下载地址会跳转
        SubjectMaskModels models = fineOnly(redirect.url());
        uint64_t first = 0u;
        const auto result = models.download(SubjectMaskLevel::Fine, cancelled_, [&first](AiModelInstallStage stage, uint64_t done, uint64_t) {
            if (stage == AiModelInstallStage::Downloading && first == 0u) first = done;
        });
        QVERIFY2(!result, result ? qPrintable(result->detail) : "");
        QVERIFY(server.lastRequest().toLower().contains("range: bytes=" + QByteArray::number(half) + "-\r\n"));
        QVERIFY(first >= static_cast<uint64_t>(half));
        QVERIFY(!models.directories()[2].empty());
        QCOMPARE(entries(levelRoot()).size(), 1);
    }

    void serverWithoutRangesStartsOver() {
        interrupt(true, kPart);
        LoopbackServer server({200, package(2).archive});
        SubjectMaskModels models = fineOnly(server.url());
        QVERIFY(!models.download(SubjectMaskLevel::Fine, cancelled_, kIgnoreStage));
        QVERIFY(server.lastRequest().toLower().contains("range: bytes=" + QByteArray::number(kPart) + "-"));
        QVERIFY(!models.directories()[2].empty());
    }

    // 留着的内容接不上就删掉，下一次从头开始就能成功。
    void uselessPartIsDropped_data() {
        QTest::addColumn<int>("kind");
        QTest::newRow("damaged") << 0;
        QTest::newRow("range not satisfiable") << 1;
        QTest::newRow("answer starts somewhere else") << 2;
    }
    void uselessPartIsDropped() {
        QFETCH(int, kind);
        const QByteArray archive = package(2).archive;
        QVERIFY(QDir().mkpath(levelRoot()));
        QVERIFY(writeFile(partial(), QByteArray(kPart, 'x')));
        std::optional<LoopbackServer> server;
        if (kind == 0) server.emplace(LoopbackServer::Response{200, archive, {}, true, -1, false, true});
        else server.emplace(LoopbackServer::Response{kind == 1 ? 416 : 206, archive.mid(kPart)});
        SubjectMaskModels models = fineOnly(server->url());
        QCOMPARE_CODE(models.download(SubjectMaskLevel::Fine, cancelled_, kIgnoreStage),
                      kind == 0 ? AiModelErrorCode::ArchiveDigestMismatch : AiModelErrorCode::ArchiveSizeMismatch);
        QCOMPARE(entries(levelRoot()), QStringList());

        LoopbackServer good({200, archive});
        SubjectMaskModels again = fineOnly(good.url());
        QVERIFY(!again.download(SubjectMaskLevel::Fine, cancelled_, kIgnoreStage));
        QVERIFY(!good.lastRequest().toLower().contains("range:"));
    }

    void partLargerThanThePackageStartsOver() {
        QVERIFY(QDir().mkpath(levelRoot()));
        QVERIFY(writeFile(partial(), package(2).archive + "more"));
        LoopbackServer server({200, package(2).archive});
        SubjectMaskModels models = fineOnly(server.url());
        QVERIFY(!models.download(SubjectMaskLevel::Fine, cancelled_, kIgnoreStage));
        QVERIFY(!server.lastRequest().toLower().contains("range:"));
    }

    void partIsNeverWrittenThroughALink() {
        const QString victim = dir_->filePath(QStringLiteral("notes.txt"));
        QVERIFY(writeFile(victim, "private"));
        QVERIFY(QDir().mkpath(levelRoot()));
        QVERIFY(QFile::link(victim, partial()));
        LoopbackServer server({200, package(2).archive});
        SubjectMaskModels models = fineOnly(server.url());
        QVERIFY(!models.download(SubjectMaskLevel::Fine, cancelled_, kIgnoreStage));
        QFile file(victim);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("private"));
    }

    void finishedDownloadIsNotRequestedAgain() {
        QVERIFY(QDir().mkpath(levelRoot()));
        QVERIFY(writeFile(partial(), package(2).archive));
        LoopbackServer server({503, {}});
        SubjectMaskModels models = fineOnly(server.url());
        QVERIFY(!models.download(SubjectMaskLevel::Fine, cancelled_, kIgnoreStage));
        QCOMPARE(server.requests(), 0);
        QVERIFY(!models.directories()[2].empty());
    }

    void partsCountAsUsedSpaceAndAreRemoved() {
        const QString old = levelRoot() + QStringLiteral("/partial-") + QString(64, u'a');
        interrupt(true, kPart);
        QVERIFY(writeFile(old, "older package"));
        SubjectMaskModels models = fineOnly(QStringLiteral("https://example.invalid/test-models.tar.gz"));
        QCOMPARE(models.usedBytes(), uint64_t{kPart + 13});
        QVERIFY(!models.remove());
        QCOMPARE(entries(levelRoot()), QStringList());

        // 换了模型包以后，旧包没下完的部分不会一直占着空间。
        QVERIFY(writeFile(old, "older package"));
        interrupt(true, kPart);
        QCOMPARE(entries(levelRoot()), QStringList{partialName()});
    }

private:
    static const ModelPackage& package(int level) {
        static const ModelPackage packages[] = {ModelPackage("v1", kKeys[0]), ModelPackage("v1", kKeys[1]), ModelPackage("v1", kKeys[2])};
        return packages[level];
    }
    SubjectMaskModels fineOnly(const QString& url) {
        return SubjectMaskModels(root_, {std::nullopt, std::nullopt, package(2).descriptor(url)}, loopbackOptions());
    }
    QString levelRoot() const { return root_ + QLatin1Char('/') + QString::fromLatin1(kKeys[2]); }
    static QString partialName() { return QStringLiteral("partial-") + sha256(package(2).archive); }
    QString partial() const { return levelRoot() + QLatin1Char('/') + partialName(); }

    // 下到 bytes 个字节时断开连接，或停住后由用户取消。
    void interrupt(bool hangUp, qsizetype bytes) {
        LoopbackServer server({200, package(2).archive, {}, true, bytes, hangUp});
        SubjectMaskModels models = fineOnly(server.url());
        const auto result = models.download(SubjectMaskLevel::Fine, cancelled_, [&](AiModelInstallStage, uint64_t done, uint64_t) {
            if (!hangUp && done == static_cast<uint64_t>(bytes)) cancelled_.store(true);
        });
        cancelled_.store(false);
        QCOMPARE_CODE(result, hangUp ? AiModelErrorCode::NetworkUnavailable : AiModelErrorCode::Cancelled);
    }

    std::optional<QTemporaryDir> dir_;
    QString root_;
    std::atomic<bool> cancelled_{false};
};

QTEST_GUILESS_MAIN(SubjectMaskModelsTests)
#include "subject_mask_models_tests.moc"
