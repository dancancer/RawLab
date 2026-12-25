#include "../ai_test_support.h"

#include "Bridge/ObjectMask/ObjectMaskModel.h"
#include "sony2fuji_object_mask.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

using namespace ai_test;
using rawlab::AiModelErrorCode;
using rawlab::AiModelInstallStage;
using rawlab::ObjectMaskModel;

namespace {

const auto kIgnoreStage = [](AiModelInstallStage, uint64_t, uint64_t) {};

rawlab::AiModelDownloadOptions loopbackOptions() {
    rawlab::AiModelDownloadOptions options;
    options.allowLoopbackHttp = true;
    options.inactivityTimeoutMs = 5000;
    return options;
}

}  // namespace

class ObjectMaskModelTests : public QObject {
    Q_OBJECT

private slots:
    void init() {
        dir_.emplace();
        QVERIFY(dir_->isValid());
        root_ = dir_->filePath(QStringLiteral("AI/ObjectMask"));
        cancelled_.store(false);
    }

    void bundledCatalogMatchesCoreKey() {
        const char* key = sony2fuji_object_mask_catalog_key();
        QVERIFY(key != nullptr);
        QCOMPARE(QString::fromLatin1(key), QStringLiteral("object-mask-onnx-mixed"));
        const auto descriptor = ObjectMaskModel::bundledDescriptor();
        QVERIFY(descriptor.has_value());
        QVERIFY(descriptor->archiveName.contains(QStringLiteral("object-mask-onnx-mixed")));
        QStringList files;
        for (const auto& entry : descriptor->entries) files.append(QString::fromStdString(entry.path));
        QVERIFY(files.contains(QStringLiteral("encoder.onnx")));
        QVERIFY(files.contains(QStringLiteral("decoder.onnx")));
        QVERIFY(files.contains(QStringLiteral("manifest.json")));
    }

    void downloadResumeVerifyAndRemove() {
        const ModelPackage pkg("v1", "object-mask-onnx-mixed");
        const qsizetype half = pkg.archive.size() / 2;

        // 模拟中途断流后自动续传
        {
            LoopbackServer cut({200, pkg.archive, {}, true, half, true});
            ObjectMaskModel model(root_, pkg.descriptor(cut.url()), loopbackOptions());
            const auto err = model.download(cancelled_, kIgnoreStage);
            QVERIFY(err && err->code == AiModelErrorCode::NetworkUnavailable);
            QCOMPARE(model.resolveVerified().status, ObjectMaskModel::Status::Missing);
            QVERIFY(model.usedBytes() >= static_cast<uint64_t>(half));
        }

        LoopbackServer full({200, pkg.archive, {}, true, -1, false, true});
        ObjectMaskModel model(root_, pkg.descriptor(full.url()), loopbackOptions());
        QVERIFY(!model.download(cancelled_, kIgnoreStage));
        QVERIFY(full.lastRequest().toLower().contains("range: bytes=" + QByteArray::number(half) + "-\r\n"));

        const auto resolved = model.resolveVerified();
        QCOMPARE(resolved.status, ObjectMaskModel::Status::Ready);
        QVERIFY(QFile::exists(resolved.directory + QStringLiteral("/model.onnx")));
        QVERIFY(model.usedBytes() > 0u);

        QVERIFY(!model.remove());
        QCOMPARE(model.usedBytes(), uint64_t{0});
        QCOMPARE(model.resolveVerified().status, ObjectMaskModel::Status::Missing);
    }

    void damagedSameSizeWeightsDeletedAndReportedOnFirstUse() {
        const ModelPackage pkg("v1", "object-mask-onnx-mixed");
        LoopbackServer server({200, pkg.archive});
        {
            ObjectMaskModel installer(root_, pkg.descriptor(server.url()), loopbackOptions());
            QVERIFY(!installer.download(cancelled_, kIgnoreStage));
        }

        // 模拟重启后磁盘权重被改写成同尺寸全零（仅比大小会漏过，必须全量 SHA-256 拦下并删掉坏包）
        const QString pkgDir = QDir(root_).filePath(pkg.descriptor().manifestSha256);
        const QString weightsPath = QDir(pkgDir).filePath(QStringLiteral("model.onnx"));
        const qint64 origSize = QFileInfo(weightsPath).size();
        QVERIFY(origSize > 0);
        QVERIFY(writeFile(weightsPath, QByteArray(origSize, '\0')));

        ObjectMaskModel freshStart(root_, pkg.descriptor(server.url()), loopbackOptions());
        const auto resolved = freshStart.resolveVerified();
        QCOMPARE(resolved.status, ObjectMaskModel::Status::Damaged);
        QVERIFY(!QFileInfo::exists(pkgDir));
        // 坏包已被删除，再次检查表现为 Missing（不再重复报损坏）
        QCOMPARE(freshStart.resolveVerified().status, ObjectMaskModel::Status::Missing);
    }

    void externalDeletionDetectedAfterVerified() {
        const ModelPackage pkg("v1", "object-mask-onnx-mixed");
        LoopbackServer server({200, pkg.archive});
        ObjectMaskModel model(root_, pkg.descriptor(server.url()), loopbackOptions());
        QVERIFY(!model.download(cancelled_, kIgnoreStage));
        const auto first = model.resolveVerified();
        QCOMPARE(first.status, ObjectMaskModel::Status::Ready);

        // 在应用外部删掉整个已安装目录
        QVERIFY(QDir(first.directory).removeRecursively());
        const auto after = model.resolveVerified();
        QCOMPARE(after.status, ObjectMaskModel::Status::Missing);
    }

private:
    std::optional<QTemporaryDir> dir_;
    QString root_;
    std::atomic<bool> cancelled_{false};
};

QTEST_GUILESS_MAIN(ObjectMaskModelTests)
#include "object_mask_model_tests.moc"
