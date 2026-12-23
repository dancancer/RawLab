#include "AiModelArchive.h"

#include <QFile>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <map>
#include <set>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

namespace rawlab {
namespace {

constexpr size_t kTarBlock = 512u;
constexpr size_t kIoChunk = 256u * 1024u;
// 结束标记之后只允许按 tar 记录大小补零，超出就当作异常数据。
constexpr uint64_t kMaxTrailingZeros = 1024u * 1024u;

class FileDescriptor {
public:
    explicit FileDescriptor(int fd = -1) noexcept : fd_(fd) {}
    ~FileDescriptor() { if (fd_ >= 0) ::close(fd_); }
    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;
    int get() const noexcept { return fd_; }
    bool closeChecked() noexcept {
        const int fd = fd_;
        fd_ = -1;
        return ::close(fd) == 0;
    }

private:
    int fd_;
};

AiModelResult systemFailure(int error) {
    return aiModelFailure(
        error == ENOSPC || error == EDQUOT ? AiModelErrorCode::DiskFull : AiModelErrorCode::FileSystem,
        QString::fromLocal8Bit(std::strerror(error))
    );
}

AiModelResult unsafe(const QString& detail) {
    return aiModelFailure(AiModelErrorCode::UnsafeArchive, detail);
}

class GzipReader {
public:
    GzipReader(int fd, const std::atomic<bool>& cancelled) : fd_(fd), cancelled_(cancelled) {
        ready_ = inflateInit2(&stream_, 16 + MAX_WBITS) == Z_OK;
    }
    ~GzipReader() { if (ready_) inflateEnd(&stream_); }
    GzipReader(const GzipReader&) = delete;
    GzipReader& operator=(const GzipReader&) = delete;

    // 读满 size 字节；gzip 流提前结束时 outRead 小于 size。
    AiModelResult read(uint8_t* out, size_t size, size_t& outRead) {
        outRead = 0u;
        if (!ready_) return aiModelFailure(AiModelErrorCode::FileSystem, QStringLiteral("zlib is unavailable"));
        while (outRead < size && !finished_) {
            if (cancelled_.load(std::memory_order_acquire)) return aiModelFailure(AiModelErrorCode::Cancelled);
            if (stream_.avail_in == 0u) {
                const ssize_t count = ::read(fd_, input_.data(), input_.size());
                if (count < 0) {
                    if (errno == EINTR) continue;
                    return systemFailure(errno);
                }
                if (count == 0) return unsafe(QStringLiteral("Truncated gzip stream"));
                stream_.next_in = input_.data();
                stream_.avail_in = static_cast<uInt>(count);
            }
            stream_.next_out = out + outRead;
            stream_.avail_out = static_cast<uInt>(size - outRead);
            const int status = inflate(&stream_, Z_NO_FLUSH);
            outRead = size - stream_.avail_out;
            if (status == Z_STREAM_END) {
                finished_ = true;
            } else if (status != Z_OK && status != Z_BUF_ERROR) {
                return unsafe(QStringLiteral("Corrupt gzip stream"));
            }
        }
        return std::nullopt;
    }

private:
    int fd_;
    const std::atomic<bool>& cancelled_;
    z_stream stream_{};
    std::array<uint8_t, 64u * 1024u> input_{};
    bool ready_ = false;
    bool finished_ = false;
};

struct TarHeader {
    std::string path;
    uint64_t size = 0u;
    char type = '0';
};

std::string fieldText(const uint8_t* field, size_t length) {
    const auto* begin = reinterpret_cast<const char*>(field);
    return std::string(begin, ::strnlen(begin, length));
}

bool parseOctal(const uint8_t* field, size_t length, uint64_t& out) {
    size_t i = 0u;
    while (i < length && field[i] == ' ') ++i;
    out = 0u;
    bool any = false;
    for (; i < length && field[i] >= '0' && field[i] <= '7'; ++i) {
        out = out * 8u + static_cast<uint64_t>(field[i] - '0');
        any = true;
    }
    for (; i < length; ++i) {
        if (field[i] != ' ' && field[i] != '\0') return false;
    }
    return any;
}

bool parseHeader(const std::array<uint8_t, kTarBlock>& block, TarHeader& out) {
    uint64_t declared = 0u;
    if (!parseOctal(&block[148], 8u, declared)) return false;
    uint64_t actual = 8u * ' ';
    for (size_t i = 0u; i < block.size(); ++i) {
        if (i < 148u || i >= 156u) actual += block[i];
    }
    if (actual != declared || !parseOctal(&block[124], 12u, out.size)) return false;
    out.type = block[156] == 0u ? '0' : static_cast<char>(block[156]);
    out.path = fieldText(&block[0], 100u);
    if (std::memcmp(&block[257], "ustar", 5u) == 0) {
        const std::string prefix = fieldText(&block[345], 155u);
        if (!prefix.empty()) out.path = prefix + "/" + out.path;
    }
    if (out.type == '5' && !out.path.empty() && out.path.back() == '/') out.path.pop_back();
    return true;
}

bool isZeroBlock(const std::array<uint8_t, kTarBlock>& block) {
    return std::all_of(block.begin(), block.end(), [](uint8_t byte) { return byte == 0u; });
}

class ModelExtractor {
public:
    ModelExtractor(GzipReader& reader, int rootFd, const AiModelDescriptor& descriptor)
        : reader_(reader), rootFd_(rootFd) {
        for (const AiModelEntry& entry : descriptor.entries) expected_.emplace(entry.path, entry);
    }

    AiModelResult run() {
        std::array<uint8_t, kTarBlock> block{};
        while (true) {
            if (auto failure = readBlock(block)) return failure;
            if (isZeroBlock(block)) return finish();
            TarHeader header;
            if (!parseHeader(block, header)) return unsafe(QStringLiteral("Invalid tar header"));
            if (auto failure = extract(header)) return failure;
        }
    }

private:
    AiModelResult readBlock(std::array<uint8_t, kTarBlock>& block) {
        size_t count = 0u;
        if (auto failure = reader_.read(block.data(), block.size(), count)) return failure;
        if (count != block.size()) return unsafe(QStringLiteral("Truncated tar stream"));
        return std::nullopt;
    }

    AiModelResult extract(const TarHeader& header) {
        const QString name = QString::fromStdString(header.path);
        // 描述符里的路径已由核心确认安全；只接受逐字相同的名字，穿越和绝对路径自然落在未声明分支。
        const auto expected = expected_.find(header.path);
        if (expected == expected_.end()) return unsafe(QStringLiteral("Undeclared archive member: %1").arg(name));
        const char type = expected->second.directory ? '5' : '0';
        if (header.type != type) return unsafe(QStringLiteral("Unexpected member type at %1").arg(name));
        if (header.size != expected->second.bytes) return unsafe(QStringLiteral("Size mismatch at %1").arg(name));
        if (!seen_.insert(header.path).second) return unsafe(QStringLiteral("Duplicate archive member: %1").arg(name));
        if (expected->second.directory) {
            return ::mkdirat(rootFd_, header.path.c_str(), 0755) == 0 ? std::nullopt : systemFailure(errno);
        }
        return writeFile(header);
    }

    AiModelResult writeFile(const TarHeader& header) {
        FileDescriptor file(::openat(
            rootFd_, header.path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0644));
        if (file.get() < 0) return systemFailure(errno);
        const uint64_t padded = (header.size + kTarBlock - 1u) / kTarBlock * kTarBlock;
        uint64_t written = 0u;
        for (uint64_t offset = 0u; offset < padded;) {
            const size_t want = static_cast<size_t>(std::min<uint64_t>(buffer_.size(), padded - offset));
            size_t count = 0u;
            if (auto failure = reader_.read(buffer_.data(), want, count)) return failure;
            if (count != want) return unsafe(QStringLiteral("Truncated archive member"));
            offset += count;
            const size_t payload = static_cast<size_t>(std::min<uint64_t>(count, header.size - written));
            for (size_t done = 0u; done < payload;) {
                const ssize_t n = ::write(file.get(), buffer_.data() + done, payload - done);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    return systemFailure(errno);
                }
                done += static_cast<size_t>(n);
            }
            written += payload;
        }
        return file.closeChecked() ? std::nullopt : systemFailure(errno);
    }

    AiModelResult finish() {
        if (seen_.size() != expected_.size()) return unsafe(QStringLiteral("Archive is missing declared members"));
        for (uint64_t total = 0u; total <= kMaxTrailingZeros;) {
            size_t count = 0u;
            if (auto failure = reader_.read(buffer_.data(), buffer_.size(), count)) return failure;
            if (std::any_of(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(count),
                            [](uint8_t byte) { return byte != 0u; })) {
                return unsafe(QStringLiteral("Unexpected data after the archive end marker"));
            }
            if (count < buffer_.size()) return std::nullopt;
            total += count;
        }
        return unsafe(QStringLiteral("Archive end padding is too large"));
    }

    GzipReader& reader_;
    int rootFd_;
    std::map<std::string, AiModelEntry> expected_;
    std::set<std::string> seen_;
    std::vector<uint8_t> buffer_ = std::vector<uint8_t>(kIoChunk);
};

}  // namespace

AiModelResult extractAiModelArchive(
    const QString& archivePath,
    const QString& destinationDir,
    const AiModelDescriptor& descriptor,
    const std::atomic<bool>& cancelled
) {
    const FileDescriptor archive(::open(QFile::encodeName(archivePath).constData(), O_RDONLY | O_CLOEXEC));
    if (archive.get() < 0) return systemFailure(errno);
    const QByteArray root = QFile::encodeName(destinationDir);
    if (::mkdir(root.constData(), 0755) != 0) return systemFailure(errno);
    const FileDescriptor rootDir(::open(root.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (rootDir.get() < 0) return systemFailure(errno);
    GzipReader reader(archive.get(), cancelled);
    return ModelExtractor(reader, rootDir.get(), descriptor).run();
}

}  // namespace rawlab
