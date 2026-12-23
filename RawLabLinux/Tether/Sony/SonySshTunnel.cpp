#include "SonySshTunnel.h"

#include "sony2fuji_c.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <vector>

namespace rawlab {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr milliseconds kPoll{50};
constexpr qsizetype kMaxOutput = 16 * 1024;

QString takeText(sony2fuji_blob* blob) {
    const QString text = QString::fromUtf8(static_cast<const char*>(blob->data), static_cast<qsizetype>(blob->size_bytes));
    sony2fuji_release_blob(blob);
    return text;
}

QString normalized(const QString& fingerprint) {
    sony2fuji_blob blob{};
    if (sony2fuji_sony_ssh_normalize_fingerprint(fingerprint.toUtf8().constData(), &blob) != SONY2FUJI_STATUS_OK) return {};
    return takeText(&blob);
}

// known_hosts 的一行是“主机 类型 公钥”，后两项正好是 OpenSSH 公钥格式。
bool readHostKey(const QString& knownHosts, SonyHostKey* key) {
    QFile file(knownHosts);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QByteArray line = file.readLine(kMaxOutput);
    if (!line.endsWith('\n')) return false;
    sony2fuji_blob blob{};
    const QByteArray publicKey = line.mid(line.indexOf(' ') + 1);
    if (sony2fuji_sony_ssh_parse_public_key_fingerprint(publicKey.constData(), &blob) != SONY2FUJI_STATUS_OK) return false;
    const QJsonObject parsed = QJsonDocument::fromJson(takeText(&blob).toUtf8()).object();
    *key = {parsed.value(QLatin1String("key_type")).toString(), parsed.value(QLatin1String("fingerprint")).toString()};
    return !key->fingerprint.isEmpty();
}

bool hasControlCharacters(const QString& text) {
    return std::any_of(text.begin(), text.end(), [](QChar ch) { return ch.category() == QChar::Other_Control; });
}

}  // namespace

SonySshTunnel::SonySshTunnel(Options options) : options_(std::move(options)) {}

SonySshTunnel::~SonySshTunnel() { close(); }

bool SonySshTunnel::fingerprintsMatch(const QString& expected, const QString& actual) {
    const QByteArray a = normalized(expected).toUtf8(), b = normalized(actual).toUtf8();
    return !a.isEmpty() && sony2fuji_sony_ssh_constant_time_equals(a.constData(), b.constData()) != 0;
}

QString SonySshTunnel::knownHosts() const { return directory_->filePath(QStringLiteral("known_hosts")); }
QString SonySshTunnel::socketPath() const { return directory_ ? directory_->filePath(QStringLiteral("ptpip")) : QString(); }

CameraError SonySshTunnel::prepare() {
    close();
    program_ = QStandardPaths::findExecutable(options_.program);
    if (program_.isEmpty()) return {CameraErrorCode::SshClientMissing, options_.program};
    // 优先用只有当前用户能进的运行时目录，它也够短，不会超过 Unix 套接字路径 107 字节的上限。
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    const QString parent = QFileInfo(runtime).isWritable() ? runtime : QDir::tempPath();
    directory_ = std::make_unique<QTemporaryDir>(parent + QStringLiteral("/rawlab-ssh-XXXXXX"));
    if (!directory_->isValid()) return {CameraErrorCode::StorageUnavailable, directory_->errorString()};
    return {};
}

CameraError SonySshTunnel::spawn(const QStringList& arguments) {
    // -F /dev/null：不受用户和系统 ssh 配置影响，否则 ProxyCommand、连接复用等设置会改变连接对象。
    QStringList all{program_, QStringLiteral("-F"), QStringLiteral("/dev/null"), QStringLiteral("-N"), QStringLiteral("-T")};
    const QStringList options{
        QStringLiteral("UserKnownHostsFile=") + knownHosts(), QStringLiteral("GlobalKnownHostsFile=/dev/null"),
        QStringLiteral("CheckHostIP=no"), QStringLiteral("UpdateHostKeys=no"), QStringLiteral("LogLevel=ERROR"),
        QStringLiteral("PubkeyAuthentication=no"), QStringLiteral("IdentityAgent=none"),
        QStringLiteral("ForwardAgent=no"), QStringLiteral("ConnectTimeout=10"),
    };
    for (const QString& option : options) all << QStringLiteral("-o") << option;
    all << arguments;

    // fork 之后、exec 之前只能调用异步信号安全的函数，参数和环境要提前备好。
    // 环境里不给 SSH_ASKPASS 和 DISPLAY，避免弹出别的密码框；也不给 LD_LIBRARY_PATH，AppImage 的库会弄坏系统 ssh。
    std::vector<QByteArray> storage;
    for (const QString& argument : std::as_const(all)) storage.push_back(argument.toLocal8Bit());
    std::vector<char*> argv;
    for (QByteArray& argument : storage) argv.push_back(argument.data());
    argv.push_back(nullptr);
    char locale[] = "LC_ALL=C", path[] = "PATH=/usr/local/bin:/usr/bin:/bin";
    char* environment[] = {locale, path, nullptr};
    const int maxDescriptor = static_cast<int>(std::min<long>(::sysconf(_SC_OPEN_MAX), 65536));
    const pid_t parent = ::getpid();

    output_.clear();
    child_ = ::forkpty(&terminal_, nullptr, nullptr, nullptr);
    if (child_ < 0) return {CameraErrorCode::CameraFault, QStringLiteral("cannot start ssh")};
    if (child_ == 0) {
        // RawLab 异常退出时 ssh 不能留在后台。
        (void)::prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (::getppid() != parent) ::_exit(127);
        sigset_t none;
        ::sigemptyset(&none);
        (void)::sigprocmask(SIG_SETMASK, &none, nullptr);
        for (int fd = 3; fd < maxDescriptor; ++fd) (void)::close(fd);
        ::execve(argv[0], argv.data(), environment);
        ::_exit(127);
    }
    (void)::fcntl(terminal_, F_SETFD, FD_CLOEXEC);
    (void)::fcntl(terminal_, F_SETFL, ::fcntl(terminal_, F_GETFL) | O_NONBLOCK);
    return {};
}

void SonySshTunnel::close() {
    if (child_ > 0) {
        (void)::kill(child_, SIGTERM);
        for (int i = 0; i < 20 && !exited(); ++i) (void)::poll(nullptr, 0, static_cast<int>(kPoll.count()));
        if (child_ > 0) {
            (void)::kill(child_, SIGKILL);
            (void)::waitpid(child_, nullptr, 0);
            child_ = -1;
        }
    }
    if (terminal_ >= 0) ::close(terminal_);
    terminal_ = -1;
    if (directory_) (void)QFile::remove(socketPath());
}

bool SonySshTunnel::exited() {
    if (child_ <= 0) return true;
    const pid_t done = ::waitpid(child_, nullptr, WNOHANG);
    if (done == 0) return false;
    child_ = -1;
    return true;
}

bool SonySshTunnel::alive() { return !exited(); }

void SonySshTunnel::readOutput() {
    char buffer[1024];
    ssize_t count = 0;
    while ((count = ::read(terminal_, buffer, sizeof(buffer))) > 0) {
        if (output_.size() < kMaxOutput) output_.append(buffer, count);
    }
}

// ssh 询问密码前会关掉终端回显。看这个状态比认提示文字可靠：提示由相机给出，措辞和语言都不固定。
bool SonySshTunnel::waitsForPassword() const {
    termios settings{};
    return ::tcgetattr(terminal_, &settings) == 0 && (settings.c_lflag & ECHO) == 0;
}

CameraError SonySshTunnel::probe(const QString& host, SonyHostKey* key, const std::atomic<bool>& abort) {
    if (CameraError error = prepare()) return error;
    probedHost_.clear();
    // 把公钥写进全新的 known_hosts 就达到目的，随后以“不提供任何凭据”的方式登录失败。
    if (CameraError error = spawn({QStringLiteral("-o"), QStringLiteral("StrictHostKeyChecking=accept-new"),
                                   QStringLiteral("-o"), QStringLiteral("BatchMode=yes"),
                                   QStringLiteral("-o"), QStringLiteral("PreferredAuthentications=none"),
                                   QStringLiteral("-p"), QString::number(options_.port),
                                   QStringLiteral("-l"), QStringLiteral("rawlab-probe"), QStringLiteral("--"), host})) {
        return error;
    }
    const auto deadline = Clock::now() + options_.timeout;
    for (;;) {
        const bool done = exited();
        readOutput();
        if (readHostKey(knownHosts(), &hostKey_)) break;
        if (abort.load(std::memory_order_acquire)) {
            close();
            return {CameraErrorCode::Cancelled, {}};
        }
        if (done || Clock::now() >= deadline) {
            close();
            return {CameraErrorCode::NoCamera, QStringLiteral("no SSH host key: ") + QString::fromLocal8Bit(output_).trimmed()};
        }
        (void)::poll(nullptr, 0, static_cast<int>(kPoll.count()));
    }
    close();
    probedHost_ = host;
    *key = hostKey_;
    return {};
}

CameraError SonySshTunnel::open(const QString& host, const SonyLogin& login, const std::atomic<bool>& abort) {
    if (probedHost_ != host || !fingerprintsMatch(login.fingerprint, hostKey_.fingerprint)) {
        return {CameraErrorCode::AccessAuthRequired, QStringLiteral("host key was not confirmed")};
    }
    const CameraError rejected{CameraErrorCode::AccessAuthRequired, QStringLiteral("login rejected"), std::nullopt,
                               CameraAccessPrompt{login.user, hostKey_.fingerprint, hostKey_.type, false, true}};
    // 终端会解释控制字符，含有它们的密码无法原样送达。
    if (login.user.isEmpty() || login.password.isEmpty() || hasControlCharacters(login.user) || hasControlCharacters(login.password)) {
        return rejected;
    }
    // known_hosts 里只有刚核对过的那把公钥。相机换了密钥时 ssh 会在询问密码之前退出。
    if (CameraError error = spawn(
            {QStringLiteral("-o"), QStringLiteral("StrictHostKeyChecking=yes"),
             QStringLiteral("-o"), QStringLiteral("PreferredAuthentications=keyboard-interactive,password"),
             QStringLiteral("-o"), QStringLiteral("NumberOfPasswordPrompts=1"),
             QStringLiteral("-o"), QStringLiteral("ExitOnForwardFailure=yes"),
             QStringLiteral("-o"), QStringLiteral("ServerAliveInterval=15"), QStringLiteral("-o"), QStringLiteral("ServerAliveCountMax=3"),
             QStringLiteral("-L"), QStringLiteral("%1:localhost:%2").arg(socketPath()).arg(options_.cameraPort),
             QStringLiteral("-p"), QString::number(options_.port), QStringLiteral("-l"), login.user, QStringLiteral("--"), host})) {
        return error;
    }
    const auto deadline = Clock::now() + options_.timeout;
    bool sent = false;
    for (;;) {
        const bool done = exited();
        readOutput();
        // 登录成功后 ssh 才会创建转发用的套接字。
        if (!done && QFile::exists(socketPath())) return {};
        if (abort.load(std::memory_order_acquire)) {
            close();
            return {CameraErrorCode::Cancelled, {}};
        }
        const bool asking = !done && !output_.trimmed().isEmpty() && waitsForPassword();
        if (asking && sent) {
            // 换一种方式又问一遍，说明刚才的密码不对。只交一次，免得相机因连续失败而锁定。
            close();
            return rejected;
        }
        if (asking) {
            QByteArray secret = login.password.toUtf8() + '\n';
            const bool written = ::write(terminal_, secret.constData(), static_cast<size_t>(secret.size())) == secret.size();
            secret.fill('\0');
            if (!written) {
                close();
                return {CameraErrorCode::CameraFault, QStringLiteral("cannot answer the password prompt")};
            }
            sent = true;
            output_.clear();
        }
        if (done || Clock::now() >= deadline) {
            close();
            if (output_.contains("Host key verification failed") || output_.contains("IDENTIFICATION HAS CHANGED")) {
                return {CameraErrorCode::AccessAuthRequired, QStringLiteral("host key changed during login"), std::nullopt,
                        CameraAccessPrompt{login.user, {}, {}, true, false}};
            }
            // 有的相机拒绝登录后直接断开，ssh 只报告连接已关闭。
            if (sent && (output_.contains("Permission denied") || output_.contains("authentication failures") || output_.contains("closed by"))) {
                return rejected;
            }
            return {CameraErrorCode::NoCamera, QStringLiteral("ssh: ") + QString::fromLocal8Bit(output_).trimmed()};
        }
        (void)::poll(nullptr, 0, static_cast<int>(kPoll.count()));
    }
}

}  // namespace rawlab
