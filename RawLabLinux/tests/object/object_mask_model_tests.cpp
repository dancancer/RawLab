#include "../ai_test_support.h"

#include "Bridge/ObjectMask/ObjectMaskModel.h"
#include "sony2fuji_object_mask.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <unistd.h>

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
        const auto descriptor = ObjectMaskModel::bundledDescriptor();
        if (key != nullptr) {
            QCOMPARE(QString::fromLatin1(key), QStringLiteral("object-mask-onnx-mixed"));
            QVERIFY(descriptor.has_value());
        } else {
            QVERIFY(!descriptor.has_value());
        }
        const auto bundled = rawlab::bundledAiModelDescriptor(nullptr, "object-mask-onnx-mixed");
        QVERIFY(bundled.has_value());
        QVERIFY(bundled->archiveName.contains(QStringLiteral("object-mask-onnx-mixed")));
        QStringList files;
        for (const auto& entry : bundled->entries) files.append(QString::fromStdString(entry.path));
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

    // 临时不可读/权限受限或 I/O 失败不能当成坏包删掉 73 MB 模型，恢复可读后应直接通过。
    void unreadableModelFileOrDirectoryKeptAndReportedAsFailed() {
        // 错误分类覆盖（在 root 容器内同样有效）
        QCOMPARE(ObjectMaskModel::classifyVerifyFailure(
                     SONY2FUJI_STATUS_INVALID_ARGUMENT,
                     R"({"reason":"invalid_argument","message":"Cannot read file"})"),
                 ObjectMaskModel::Status::Failed);
        QCOMPARE(ObjectMaskModel::classifyVerifyFailure(
                     SONY2FUJI_STATUS_IO_ERROR,
                     R"({"reason":"ai_model_error","message":"Unable to iterate package directory"})"),
                 ObjectMaskModel::Status::Failed);
        QCOMPARE(ObjectMaskModel::classifyVerifyFailure(
                     SONY2FUJI_STATUS_INVALID_ARGUMENT,
                     R"({"reason":"ai_model_error","message":"Unable to stat package member: model.onnx"})"),
                 ObjectMaskModel::Status::Failed);
        QCOMPARE(ObjectMaskModel::classifyVerifyFailure(SONY2FUJI_STATUS_OUT_OF_MEMORY, {}),
                 ObjectMaskModel::Status::OutOfMemory);
        QCOMPARE(ObjectMaskModel::classifyVerifyFailure(
                     SONY2FUJI_STATUS_INVALID_ARGUMENT,
                     R"({"reason":"ai_model_error","message":"File SHA-256 mismatch at model.onnx"})"),
                 ObjectMaskModel::Status::Damaged);

        if (::geteuid() == 0) return;  // root 拥有 CAP_DAC_OVERRIDE，chmod 000 仍可读

        const ModelPackage pkg("v1", "object-mask-onnx-mixed");
        LoopbackServer server({200, pkg.archive});
        {
            ObjectMaskModel installer(root_, pkg.descriptor(server.url()), loopbackOptions());
            QVERIFY(!installer.download(cancelled_, kIgnoreStage));
        }

        const QString pkgDir = QDir(root_).filePath(pkg.descriptor().manifestSha256);
        const QString weightsPath = QDir(pkgDir).filePath(QStringLiteral("model.onnx"));
        const QFileDevice::Permissions origFilePerms = QFileInfo(weightsPath).permissions();
        const QFileDevice::Permissions origDirPerms = QFileInfo(pkgDir).permissions();
        const auto restore = qScopeGuard([&] {
            QFile::setPermissions(pkgDir, origDirPerms);
            QFile::setPermissions(weightsPath, origFilePerms);
        });

        // 1. 单个权重文件临时不可读：必须保留模型目录与文件，返回 Failed
        QVERIFY(QFile::setPermissions(weightsPath, QFileDevice::Permissions{}));
        QVERIFY(!QFile(weightsPath).open(QIODevice::ReadOnly));
        {
            ObjectMaskModel freshStart(root_, pkg.descriptor(server.url()), loopbackOptions());
            const auto failed = freshStart.resolveVerified();
            QCOMPARE(failed.status, ObjectMaskModel::Status::Failed);
            QVERIFY(QFileInfo::exists(pkgDir));
            QVERIFY(QFileInfo::exists(weightsPath));

            QVERIFY(QFile::setPermissions(weightsPath, origFilePerms));
            const auto recovered = freshStart.resolveVerified();
            QCOMPARE(recovered.status, ObjectMaskModel::Status::Ready);
        }

        // 2. 模型目录临时不可遍历：同样必须保留模型目录，返回 Failed，恢复后 Ready
        QVERIFY(QFile::setPermissions(pkgDir, QFileDevice::Permissions{}));
        {
            ObjectMaskModel freshStart(root_, pkg.descriptor(server.url()), loopbackOptions());
            const auto failed = freshStart.resolveVerified();
            QCOMPARE(failed.status, ObjectMaskModel::Status::Failed);
            QVERIFY(QFileInfo::exists(pkgDir));

            QVERIFY(QFile::setPermissions(pkgDir, origDirPerms));
            const auto recovered = freshStart.resolveVerified();
            QCOMPARE(recovered.status, ObjectMaskModel::Status::Ready);
        }
    }

private:
    std::optional<QTemporaryDir> dir_;
    QString root_;
    std::atomic<bool> cancelled_{false};
};

QTEST_GUILESS_MAIN(ObjectMaskModelTests)
#include "object_mask_model_tests.moc"
