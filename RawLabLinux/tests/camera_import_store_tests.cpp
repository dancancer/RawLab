#include <QtTest/QtTest>

#include "Tether/CameraImportStore.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace rawlab;

// 替换进程内的 flock，重现网络盘的行为。NFS 要求独占锁的文件以可写方式打开，
// SMB 上锁被别人占着时返回 EACCES 而不是 EWOULDBLOCK（flock(2)）。
namespace {
enum class LockRule { Local, Nfs, Smb, Unsupported } lockRule = LockRule::Local;
}
extern "C" int flock(int fd, int operation) noexcept {
    const bool exclusive = (operation & LOCK_EX) != 0;
    if (exclusive && lockRule == LockRule::Nfs && (::fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY) {
        errno = EBADF;
        return -1;
    }
    if (exclusive && (operation & LOCK_NB) != 0 && lockRule == LockRule::Unsupported) {
        errno = ENOLCK;
        return -1;
    }
    const int result = static_cast<int>(::syscall(SYS_flock, fd, operation));
    if (result != 0 && errno == EWOULDBLOCK && lockRule == LockRule::Smb) errno = EACCES;
    return result;
}

namespace {

constexpr qint64 kShotAt = 1700000000;
const QString kCamera = QStringLiteral("ILCE-7M4-0011aabb");

QByteArray payload(char seed, int size = 300000) {
    QByteArray bytes(size, seed);
    for (int i = 0; i < size; i += 997) bytes[i] = static_cast<char>(i / 997 + seed);
    return bytes;
}

CardPhoto cardPhoto(const QString& name, const QByteArray& bytes, qint64 modified = kShotAt) {
    return {QStringLiteral("/store_00010001/DCIM/100MSDCF"), name, static_cast<quint64>(bytes.size()), modified};
}

MemoryCapture memoryCapture(const QByteArray& bytes) {
    return {QStringLiteral("/"), QStringLiteral("capt0000.arw"), static_cast<quint64>(bytes.size()),
            QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())};
}

// 子进程把内存拍摄全部写进半成品后崩溃，没来得及校验和改名。
void crashWhileStoring(const CameraImportStore::Locations& locations, const QByteArray& bytes) {
    const pid_t child = ::fork();
    if (child == 0) {
        CameraImportStore store(locations);
        CameraError error;
        auto* transfer = store.begin(kCamera, memoryCapture(bytes), &error).release();
        transfer->write(bytes.constData(), static_cast<size_t>(bytes.size()));
        ::_exit(0);
    }
    ::waitpid(child, nullptr, 0);
}

struct Outcome {
    CameraError error;
    ImportedOriginal original;
};

Outcome importPhoto(CameraImportStore& store, const CapturedPhoto& photo, const QByteArray& bytes,
                    const QString& source = kCamera) {
    Outcome out;
    const auto transfer = store.begin(source, photo, &out.error);
    if (!transfer) return out;
    for (qsizetype at = 0; at < bytes.size(); at += 65536) {
        const QByteArrayView block = QByteArrayView(bytes).sliced(at, std::min<qsizetype>(65536, bytes.size() - at));
        transfer->write(block.data(), static_cast<size_t>(block.size()));
    }
    out.error = transfer->commit(&out.original);
    return out;
}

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

struct Sandbox {
    QTemporaryDir dir;
    QString root = dir.filePath(QStringLiteral("Pictures/RawLab Imports"));
    QString metadata = dir.filePath(QStringLiteral("data/CameraImports"));
    CameraImportStore::Locations locations() const { return {root, metadata}; }
    QStringList originals(const QString& source = kCamera) const {
        return QDir(QDir(root).filePath(source)).entryList(QDir::Files | QDir::Hidden, QDir::Name);
    }
    QStringList partials() const {
        return QDir(root + QStringLiteral("/.partial")).entryList(QDir::Files | QDir::Hidden);
    }
    QByteArray original(const QString& name) const { return readFile(root + QLatin1Char('/') + kCamera + QLatin1Char('/') + name); }
};

struct EnvironmentOverride {
    QByteArray name, saved;
    bool had;
    EnvironmentOverride(const char* n, const QString& value) : name(n), saved(qgetenv(n)), had(qEnvironmentVariableIsSet(n)) {
        qputenv(n, value.toUtf8());
    }
    ~EnvironmentOverride() { had ? qputenv(name.constData(), saved) : qunsetenv(name.constData()); }
};

// 让子进程执行 work，在第 stopAt 次系统调用进出时 SIGKILL。返回 true 表示子进程在此之前就做完了。
template <typename Work>
bool runAndKillAtSyscall(int stopAt, Work work) {
    const pid_t child = ::fork();
    if (child == 0) {
        ::ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
        ::raise(SIGSTOP);
        work();
        ::_exit(0);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    for (int i = 0; i < stopAt && WIFSTOPPED(status); ++i) {
        ::ptrace(PTRACE_SYSCALL, child, nullptr, nullptr);
        ::waitpid(child, &status, 0);
    }
    if (WIFEXITED(status)) return true;
    ::kill(child, SIGKILL);
    ::waitpid(child, &status, 0);
    return false;
}

}  // namespace

class CameraImportStoreTests : public QObject {
    Q_OBJECT

private slots:
    void defaultsFollowTheUsersPicturesFolder() {
        QTemporaryDir home;
        writeFile(home.filePath(QStringLiteral("config/user-dirs.dirs")), "XDG_PICTURES_DIR=\"$HOME/图片\"\n");
        const EnvironmentOverride homeDir("HOME", home.path());
        const EnvironmentOverride config("XDG_CONFIG_HOME", home.filePath(QStringLiteral("config")));
        const EnvironmentOverride data("XDG_DATA_HOME", home.filePath(QStringLiteral("share")));
        const EnvironmentOverride override("RAWLAB_DATA_DIR", QString());
        CameraImportStore::Locations locations = CameraImportStore::Locations::defaults();
        QCOMPARE(locations.originalsRoot, home.filePath(QStringLiteral("图片/RawLab Imports")));
        QCOMPARE(locations.metadataDir, home.filePath(QStringLiteral("share/RawLab/CameraImports")));

        QVERIFY(QFile::remove(home.filePath(QStringLiteral("config/user-dirs.dirs"))));
        locations = CameraImportStore::Locations::defaults();
        QCOMPARE(locations.originalsRoot, home.filePath(QStringLiteral("Pictures/RawLab Imports")));
    }

    void importsAVerifiedCopyAndKeepsTheCameraName() {
        Sandbox box;
        CameraImportStore store(box.locations());
        const QByteArray bytes = payload('a');
        const Outcome out = importPhoto(store, cardPhoto(QStringLiteral("DSC00001.ARW"), bytes), bytes);
        QVERIFY2(!out.error, qPrintable(out.error.detail));
        QCOMPARE(out.original.path, QDir(box.root).filePath(kCamera + QStringLiteral("/DSC00001.ARW")));
        QCOMPARE(readFile(out.original.path), bytes);
        QCOMPARE(out.original.sha256.toLatin1(), QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        QCOMPARE(out.original.cameraName, QStringLiteral("DSC00001.ARW"));
        QCOMPARE(QFileInfo(out.original.path).lastModified().toSecsSinceEpoch(), kShotAt);
        QVERIFY(!out.original.reused && !out.original.fromCameraMemory);
        QVERIFY(box.partials().isEmpty());
    }

    void repeatedSonyTetherNamesNeverCollide() {
        Sandbox box;
        CameraImportStore store(box.locations());
        const QByteArray first = payload('a'), second = payload('b');
        const Outcome a = importPhoto(store, memoryCapture(first), first);
        const Outcome b = importPhoto(store, memoryCapture(second), second);
        QVERIFY(!a.error && !b.error);
        QVERIFY(a.original.path != b.original.path);
        QCOMPARE(readFile(a.original.path), first);
        QCOMPARE(readFile(b.original.path), second);
        QCOMPARE(b.original.cameraName, QStringLiteral("capt0000.arw"));
        QVERIFY(b.original.fromCameraMemory);
    }

    void sameCardNameWithNewContentGetsItsOwnFile() {
        Sandbox box;
        CameraImportStore store(box.locations());
        const QByteArray first = payload('a'), second = payload('b');
        QVERIFY(!importPhoto(store, cardPhoto(QStringLiteral("DSC00001.ARW"), first), first).error);
        QVERIFY(!importPhoto(store, cardPhoto(QStringLiteral("DSC00001.ARW"), second), second).error);
        QCOMPARE(box.originals(), (QStringList{QStringLiteral("DSC00001-2.ARW"), QStringLiteral("DSC00001.ARW")}));
        QCOMPARE(box.original(QStringLiteral("DSC00001.ARW")), first);
        QCOMPARE(box.original(QStringLiteral("DSC00001-2.ARW")), second);
    }

    void aFileTheUserPutThereIsNeverOverwritten() {
        Sandbox box;
        writeFile(box.root + QLatin1Char('/') + kCamera + QStringLiteral("/DSC00001.ARW"), "user file");
        CameraImportStore store(box.locations());
        const QByteArray bytes = payload('a');
        const Outcome out = importPhoto(store, cardPhoto(QStringLiteral("DSC00001.ARW"), bytes), bytes);
        QVERIFY(!out.error);
        QCOMPARE(box.original(QStringLiteral("DSC00001.ARW")), QByteArray("user file"));
        QCOMPARE(readFile(out.original.path), bytes);
    }

    void importingTheSameContentTwiceReusesTheOriginal() {
        Sandbox box;
        const QByteArray bytes = payload('a');
        QString path;
        {
            CameraImportStore store(box.locations());
            path = importPhoto(store, cardPhoto(QStringLiteral("DSC00001.ARW"), bytes), bytes).original.path;
        }
        CameraImportStore reopened(box.locations());
        const Outcome again = importPhoto(reopened, cardPhoto(QStringLiteral("DSC00001.ARW"), bytes), bytes);
        QVERIFY(!again.error);
        QVERIFY(again.original.reused);
        QCOMPARE(again.original.path, path);
        QCOMPARE(box.originals().size(), 1);
        QVERIFY(box.partials().isEmpty());

        // 用户改写过本机文件后，它不再是原件：重新导入一份，改过的那份不动。
        writeFile(path, "edited");
        const Outcome restored = importPhoto(reopened, cardPhoto(QStringLiteral("DSC00001.ARW"), bytes), bytes);
        QVERIFY(!restored.error && !restored.original.reused);
        QCOMPARE(readFile(path), QByteArray("edited"));
        QCOMPARE(readFile(restored.original.path), bytes);
    }

    void camerasAreKeptApart() {
        CameraInfo one, two;
        one.model = two.model = QStringLiteral("ILCE-7M4");
        one.serial = QStringLiteral("00000000000000001234567890");
        two.serial = QStringLiteral("00000000000000001234567891");
        QVERIFY(one.sourceId() != two.sourceId());
        QCOMPARE(one.sourceId(), CameraInfo(one).sourceId());
        QVERIFY(one.sourceId().startsWith(QStringLiteral("ILCE-7M4-")));
        QVERIFY(!one.sourceId().contains(QStringLiteral("1234567890")));

        Sandbox box;
        CameraImportStore store(box.locations());
        const QByteArray bytes = payload('a');
        const Outcome a = importPhoto(store, cardPhoto(QStringLiteral("DSC00001.ARW"), bytes), bytes, one.sourceId());
        const Outcome b = importPhoto(store, cardPhoto(QStringLiteral("DSC00001.ARW"), bytes), bytes, two.sourceId());
        QVERIFY(!a.error && !b.error && !b.original.reused);
        QCOMPARE(box.originals(one.sourceId()), QStringList{QStringLiteral("DSC00001.ARW")});
        QCOMPARE(box.originals(two.sourceId()), QStringList{QStringLiteral("DSC00001.ARW")});
    }

    void hostileCameraNamesStayInsideTheImportFolder() {
        Sandbox box;
        CameraImportStore store(box.locations());
        const QByteArray bytes = payload('a');
        const Outcome out = importPhoto(store, cardPhoto(QStringLiteral("../../../.evil.ARW"), bytes), bytes);
        QVERIFY(!out.error);
        QCOMPARE(QFileInfo(out.original.path).absolutePath(), QDir(box.root).filePath(kCamera));
        QVERIFY(!QFileInfo(out.original.path).isHidden());
        QCOMPARE(readFile(out.original.path), bytes);
    }

    void aShortDownloadLeavesNothingBehind() {
        Sandbox box;
        CameraImportStore store(box.locations());
        const QByteArray bytes = payload('a');
        const Outcome out = importPhoto(store, cardPhoto(QStringLiteral("DSC00001.ARW"), bytes), bytes.chopped(1));
        QCOMPARE(out.error.code, CameraErrorCode::TransferIncomplete);
        QVERIFY(box.originals().isEmpty());
        QVERIFY(box.partials().isEmpty());
    }

    void aDiskThatFillsUpMidWriteIsReportedAndRecoverable() {
        Sandbox box;
        CameraImportStore store(box.locations());
        const QByteArray bytes = payload('a', 3 << 20);
        const CardPhoto photo = cardPhoto(QStringLiteral("DSC00001.ARW"), bytes);

        // 用文件大小上限让真实的 write() 中途失败，效果等同磁盘写满。
        struct rlimit before {};
        QCOMPARE(::getrlimit(RLIMIT_FSIZE, &before), 0);
        struct rlimit small = before;
        small.rlim_cur = 1 << 20;
        const auto handler = ::signal(SIGXFSZ, SIG_IGN);
        QCOMPARE(::setrlimit(RLIMIT_FSIZE, &small), 0);
        const Outcome full = importPhoto(store, photo, bytes);
        QCOMPARE(::setrlimit(RLIMIT_FSIZE, &before), 0);
        ::signal(SIGXFSZ, handler);

        QCOMPARE(full.error.code, CameraErrorCode::StorageFull);
        QVERIFY(box.originals().isEmpty());
        QVERIFY(box.partials().isEmpty());
        const Outcome retried = importPhoto(store, photo, bytes);
        QVERIFY(!retried.error);
        QCOMPARE(readFile(retried.original.path), bytes);
    }

    void notEnoughSpaceIsReportedBeforeDownloading() {
        Sandbox box;
        CameraImportStore store(box.locations());
        CardPhoto photo = cardPhoto(QStringLiteral("DSC00001.ARW"), {});
        photo.size = 1ull << 60;
        CameraError error;
        QVERIFY(!store.begin(kCamera, photo, &error));
        QCOMPARE(error.code, CameraErrorCode::StorageFull);
        QVERIFY(box.partials().isEmpty());
    }

    void anUnusableFolderIsReported() {
        Sandbox box;
        writeFile(box.dir.filePath(QStringLiteral("Pictures")), "a file where the folder should be");
        CameraImportStore store(box.locations());
        const QByteArray bytes = payload('a');
        QCOMPARE(importPhoto(store, memoryCapture(bytes), bytes).error.code, CameraErrorCode::StorageUnavailable);
    }

    // 在导入过程的每一次系统调用处杀掉进程，恢复后都必须是“完整原件”或“没有原件”。
    void everyCrashPointRecovers_data() {
        QTest::addColumn<bool>("fromMemory");
        QTest::newRow("card") << false;
        QTest::newRow("camera memory") << true;
    }
    void everyCrashPointRecovers() {
        QFETCH(bool, fromMemory);
        const QByteArray bytes = payload('a', 100000);
        const CapturedPhoto photo = fromMemory ? CapturedPhoto(memoryCapture(bytes))
                                               : CapturedPhoto(cardPhoto(QStringLiteral("DSC00001.ARW"), bytes));
        int crashes = 0, recovered = 0, discarded = 0, damaged = 0;
        // 系统调用进入和返回各停一次；第 k 次返回时的磁盘状态与第 k+1 次进入时相同，隔一个取一个即可。
        for (int stopAt = 1;; stopAt += 2) {
            Sandbox box;
            const bool finished = runAndKillAtSyscall(stopAt, [&] {
                CameraImportStore store(box.locations());
                (void)importPhoto(store, photo, bytes);
            });
            qint64 leftover = 0;
            for (const QString& name : box.partials()) leftover += QFileInfo(box.root + QStringLiteral("/.partial/") + name).size();
            const bool alreadyPublished = !box.originals().isEmpty();

            CameraImportStore store(box.locations());
            CameraRecoveryReport report;
            const CameraError error = store.recover(&report);
            QVERIFY2(!error, qPrintable(error.detail));
            const QStringList originals = box.originals();
            QVERIFY(originals.size() <= 1);
            if (!originals.isEmpty()) QCOMPARE(box.original(originals.first()), bytes);
            QVERIFY(!alreadyPublished || originals.size() == 1);
            if (finished) {
                QCOMPARE(originals.size(), 1);
                QVERIFY(report.isEmpty());
                break;
            }
            ++crashes;
            recovered += report.recovered.size();
            discarded += report.discarded;
            damaged += report.damaged.size();
            QCOMPARE(box.partials().size(), report.damaged.size());
            // 相机内存里的照片已经不在相机里：收到过任何字节都不能悄悄消失。
            if (fromMemory && leftover > 0 && !alreadyPublished) QCOMPARE(report.recovered.size() + report.damaged.size(), 1);
            if (fromMemory && leftover == bytes.size() && !alreadyPublished) QCOMPARE(report.recovered.size(), 1);

            CameraRecoveryReport second;
            QVERIFY(!store.recover(&second));
            QVERIFY(second.recovered.isEmpty() && second.damaged.isEmpty() && second.discarded == 0);
            const Outcome again = importPhoto(store, photo, bytes);
            QVERIFY2(!again.error, qPrintable(again.error.detail));
            QCOMPARE(box.originals().size(), 1);
            QCOMPARE(readFile(again.original.path), bytes);
        }
        qInfo("%d crash points: %d recovered, %d discarded, %d damaged", crashes, recovered, discarded, damaged);
        QVERIFY(recovered > 0);
        QVERIFY(fromMemory ? damaged > 0 : discarded > 0);
        QVERIFY(fromMemory || damaged == 0);
    }

    void recoveryLeavesATransferInProgressAlone_data() {
        QTest::addColumn<int>("rule");
        QTest::newRow("local disk") << int(LockRule::Local);
        QTest::newRow("smb") << int(LockRule::Smb);
    }
    void recoveryLeavesATransferInProgressAlone() {
        QFETCH(int, rule);
        Sandbox box;
        CameraImportStore writer(box.locations());
        const QByteArray bytes = payload('a');
        CameraError error;
        ImportedOriginal original;
        const auto transfer = writer.begin(kCamera, cardPhoto(QStringLiteral("DSC00001.ARW"), bytes), &error);
        QVERIFY(transfer);
        transfer->write(bytes.constData(), static_cast<size_t>(bytes.size()));

        CameraImportStore other(box.locations());
        CameraRecoveryReport report;
        lockRule = static_cast<LockRule>(rule);
        const CameraError inUse = other.recover(&report);
        lockRule = LockRule::Local;
        QVERIFY2(!inUse, qPrintable(inUse.detail));
        QVERIFY(report.isEmpty());
        QVERIFY(!transfer->commit(&original));
        QCOMPARE(readFile(original.path), bytes);
    }

    void leftoversInAnOldImportFolderAreFinishedThere() {
        Sandbox box;
        const QByteArray bytes = payload('a');
        crashWhileStoring(box.locations(), bytes);

        CameraImportStore moved({box.dir.filePath(QStringLiteral("elsewhere")), box.metadata});
        CameraRecoveryReport report;
        QVERIFY(!moved.recover(&report));
        QCOMPARE(report.recovered.size(), 1);
        QCOMPARE(QFileInfo(report.recovered.first().path).absolutePath(), QDir(box.root).filePath(kCamera));
        QCOMPARE(readFile(report.recovered.first().path), bytes);
    }

    void leftoversOnAnUnmountedDiskWaitUntilItIsBack() {
        Sandbox box;
        const QByteArray bytes = payload('a');
        crashWhileStoring(box.locations(), bytes);
        const QString unplugged = box.dir.filePath(QStringLiteral("unplugged"));
        QVERIFY(QDir().rename(box.root, unplugged));

        CameraImportStore store(box.locations());
        CameraRecoveryReport report;
        QVERIFY(!store.recover(&report));
        QVERIFY(report.isEmpty());
        QVERIFY(QDir().rename(unplugged, box.root));
        QVERIFY(!store.recover(&report));
        QCOMPARE(report.recovered.size(), 1);
        QCOMPARE(readFile(report.recovered.first().path), bytes);
    }

    void recoveryWorksOnNetworkDisks() {
        Sandbox box;
        const QByteArray bytes = payload('a');
        crashWhileStoring(box.locations(), bytes);
        CameraImportStore store(box.locations());
        CameraRecoveryReport report;

        lockRule = LockRule::Unsupported;
        const CameraError error = store.recover(&report);
        lockRule = LockRule::Local;
        QCOMPARE(error.code, CameraErrorCode::StorageUnavailable);
        QVERIFY(report.isEmpty());
        QCOMPARE(box.partials().size(), 1);

        lockRule = LockRule::Nfs;
        const CameraError onNfs = store.recover(&report);
        lockRule = LockRule::Local;
        QVERIFY2(!onNfs, qPrintable(onNfs.detail));
        QCOMPARE(report.recovered.size(), 1);
        QCOMPARE(readFile(report.recovered.first().path), bytes);
    }

    // 断电后文件大小对、内容却没落盘（尾部是零）很常见，不能当成完整照片。
    void aLeftoverWithTheRightSizeButWrongContentIsKeptAsDamaged() {
        Sandbox box;
        crashWhileStoring(box.locations(), payload('a'));
        const QString partial = box.root + QStringLiteral("/.partial/") + box.partials().first();
        QFile file(partial);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.seek(200000));
        file.write(QByteArray(100000, '\0'));
        file.close();

        CameraImportStore store(box.locations());
        CameraRecoveryReport report;
        QVERIFY(!store.recover(&report));
        QVERIFY(report.recovered.isEmpty());
        QCOMPARE(report.damaged, QStringList{partial});
        QVERIFY(QFile::exists(partial));
        QVERIFY(box.originals().isEmpty());
    }

    void longCameraNamesAreShortenedToFit_data() {
        QTest::addColumn<QString>("stem");
        QTest::newRow("three-byte characters") << QString(100, QChar(0x7167));
        // 62 个四字节字符加扩展名是 252 字节，半个字符按替换符算 3 字节，正好塞得下。
        QTest::newRow("surrogate pairs") << QString::fromUtf8("\xF0\x9F\x93\xB7").repeated(90);
    }
    void longCameraNamesAreShortenedToFit() {
        QFETCH(QString, stem);
        Sandbox box;
        CameraImportStore store(box.locations());
        const QString name = stem + QStringLiteral(".ARW");
        for (const char seed : {'a', 'b'}) {
            const Outcome out = importPhoto(store, cardPhoto(name, payload(seed)), payload(seed));
            QVERIFY2(!out.error, qPrintable(out.error.detail));
            QCOMPARE(readFile(out.original.path), payload(seed));
            QCOMPARE(out.original.cameraName, name);
            const QString stored = QFileInfo(out.original.path).fileName();
            QVERIFY(stored.endsWith(seed == 'a' ? QStringLiteral(".ARW") : QStringLiteral("-2.ARW")));
            QVERIFY(stored.toUtf8().size() > 240);
            QVERIFY(stem.startsWith(stored.chopped(seed == 'a' ? 4 : 6)));
            // 截断半个字符的话，磁盘上的名字会与记录的不同。
            QVERIFY(box.originals().contains(stored));
        }
        MemoryCapture capture = memoryCapture(payload('c'));
        capture.name = name;
        const Outcome out = importPhoto(store, capture, payload('c'));
        QVERIFY2(!out.error, qPrintable(out.error.detail));
        QVERIFY(out.original.path.endsWith(QStringLiteral(".ARW")));
    }

    void parallelProcessesShareTheFolderSafely() {
        Sandbox box;
        constexpr int kProcesses = 4, kPhotos = 12;
        std::vector<pid_t> children;
        for (int process = 0; process < kProcesses; ++process) {
            const pid_t child = ::fork();
            if (child == 0) {
                CameraImportStore store(box.locations());
                bool ok = true;
                for (int i = 0; i < kPhotos; ++i) {
                    // 每个进程导入同一批照片（应只留一份），外加一张同名但内容各不相同的。
                    const QByteArray shared = payload(static_cast<char>('a' + i), 20000);
                    ok = ok && !importPhoto(store, cardPhoto(QStringLiteral("IMG_%1.CR3").arg(i), shared), shared).error;
                }
                const QByteArray own = payload(static_cast<char>('A' + process), 20000);
                ok = ok && !importPhoto(store, cardPhoto(QStringLiteral("SAME.CR3"), own), own).error;
                ::_exit(ok ? 0 : 1);
            }
            children.push_back(child);
        }
        for (const pid_t child : children) {
            int status = 0;
            ::waitpid(child, &status, 0);
            QVERIFY(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }
        QSet<QByteArray> contents;
        for (const QString& name : box.originals()) contents.insert(box.original(name));
        QCOMPARE(box.originals().size(), kPhotos + kProcesses);
        QCOMPARE(contents.size(), kPhotos + kProcesses);
        QVERIFY(box.partials().isEmpty());
    }

    void aKnownCardPhotoIsRecognisedWithoutDownloadingIt() {
        Sandbox box;
        CameraImportStore store(box.locations());
        const QByteArray bytes = payload('a');
        const CardPhoto photo = cardPhoto(QStringLiteral("DSC00001.ARW"), bytes);
        quint64 bytesRead = 0;
        const auto readerFor = [&bytesRead](const QByteArray& card) {
            return [&bytesRead, card](quint64 offset, char* buffer, size_t size) {
                std::memcpy(buffer, card.constData() + offset, size);
                bytesRead += size;
                return true;
            };
        };
        QVERIFY(!store.findImported(kCamera, photo, readerFor(bytes)));
        const QString path = importPhoto(store, photo, bytes).original.path;

        const auto known = store.findImported(kCamera, photo, readerFor(bytes));
        QVERIFY(known);
        QCOMPARE(known->path, path);
        QVERIFY(known->reused);
        QVERIFY(bytesRead > 0 && bytesRead < static_cast<quint64>(bytes.size()));

        // 格式化后计数器从头开始，名字、大小、时间碰巧全同，但内容不是同一张。
        QVERIFY(!store.findImported(kCamera, photo, readerFor(payload('b'))));
        QVERIFY(!store.findImported(QStringLiteral("other-camera"), photo, readerFor(bytes)));
        QVERIFY(!store.findImported(kCamera, photo, [](quint64, char*, size_t) { return false; }));
        QVERIFY(QFile::remove(path));
        QVERIFY(!store.findImported(kCamera, photo, readerFor(bytes)));
    }

    void aTornManifestTailDoesNotLoseEarlierRecords() {
        Sandbox box;
        const QByteArray first = payload('a'), second = payload('b');
        {
            CameraImportStore store(box.locations());
            QVERIFY(!importPhoto(store, cardPhoto(QStringLiteral("DSC00001.ARW"), first), first).error);
        }
        QFile manifest(QDir(box.metadata).filePath(QStringLiteral("manifest.jsonl")));
        QVERIFY(manifest.open(QIODevice::Append));
        manifest.write("{\"op\":\"begin\",\"id\":\"torn");
        manifest.close();

        CameraImportStore store(box.locations());
        QVERIFY(!importPhoto(store, cardPhoto(QStringLiteral("DSC00002.ARW"), second), second).error);
        CameraImportStore reopened(box.locations());
        QVERIFY(importPhoto(reopened, cardPhoto(QStringLiteral("DSC00001.ARW"), first), first).original.reused);
        QVERIFY(importPhoto(reopened, cardPhoto(QStringLiteral("DSC00002.ARW"), second), second).original.reused);
        CameraRecoveryReport report;
        QVERIFY(!reopened.recover(&report));
        QCOMPARE(report.unreadableRecords, 1);
        QVERIFY(report.isEmpty());
    }
};

QTEST_GUILESS_MAIN(CameraImportStoreTests)
#include "camera_import_store_tests.moc"
