import Darwin
import Foundation
import zlib

/// 流式单成员 gzip + USTAR 解包器：按小块解压并直接落盘，不依赖外部 /usr/bin/tar 或 Process。
/// 仅接受单个 gzip 成员及普通文件与目录，拒绝符号链接、硬链接、特殊条目、越界路径与超出目录声明的字节数。
enum AIModelPackageArchive {
    typealias ChunkWriter = (Int32, UnsafeRawBufferPointer) throws -> Void

    private static let blockSize = 512
    private static let ioChunkSize = 64 * 1024

    static func extract(
        at archiveURL: URL,
        to stagingURL: URL,
        maxUnpackedBytes: UInt64,
        maxEntries: Int = 4096,
        cancellation: AIModelInstallCancellation,
        writeChunk: ChunkWriter? = nil
    ) throws {
        if cancellation.isCancelled { throw AIModelPackageError.cancelled }
        let writer = writeChunk ?? defaultWriteChunk
        let entryCap = max(64, maxEntries * 2 + 32)
        let headerAllowance = UInt64(entryCap) * 1024 + 131_072
        let (streamCap, overflow) = maxUnpackedBytes.addingReportingOverflow(headerAllowance)
        let maxTarBytes = overflow ? UInt64.max : streamCap

        let reader = try SingleMemberGzipReader(
            url: archiveURL,
            maxOutputBytes: maxTarBytes,
            cancellation: cancellation
        )
        defer { reader.close() }

        var totalFileBytes: UInt64 = 0
        var seenEntries = 0
        var sawZeroBlock = false
        var zeroBlocksCount = 0

        while let block = try reader.readTarBlock() {
            if cancellation.isCancelled { throw AIModelPackageError.cancelled }
            if Self.isAllZero(block) {
                sawZeroBlock = true
                zeroBlocksCount += 1
                continue
            }
            if sawZeroBlock {
                throw AIModelPackageError.memberVerificationFailed("Non-zero tar block after end-of-archive marker")
            }
            seenEntries += 1
            if seenEntries > entryCap {
                throw AIModelPackageError.memberVerificationFailed("Archive entry count exceeds catalog limit")
            }
            let header = try Self.parseHeader(block)
            try Self.extractEntry(
                header: header,
                from: reader,
                into: stagingURL,
                totalFileBytes: &totalFileBytes,
                maxUnpackedBytes: maxUnpackedBytes,
                cancellation: cancellation,
                writer: writer
            )
        }

        guard sawZeroBlock, zeroBlocksCount >= 2 else {
            throw AIModelPackageError.archiveExtractionFailed(1)
        }
    }

    private struct TarHeader {
        enum EntryKind {
            case file
            case directory
        }
        let path: String
        let kind: EntryKind
        let size: UInt64
    }

    private static func parseHeader(_ block: Data) throws -> TarHeader {
        guard block.count == blockSize else {
            throw AIModelPackageError.archiveExtractionFailed(1)
        }
        let magic = [UInt8](block[257..<262])
        guard magic == [0x75, 0x73, 0x74, 0x61, 0x72] else {
            throw AIModelPackageError.archiveExtractionFailed(1)
        }
        let expectedChecksum = try parseOctal(block[148..<156])
        var unsignedSum: UInt64 = 0
        for idx in 0..<blockSize {
            let byte: UInt8 = (148..<156).contains(idx) ? 0x20 : block[block.startIndex + idx]
            unsignedSum += UInt64(byte)
        }
        guard unsignedSum == expectedChecksum else {
            throw AIModelPackageError.archiveExtractionFailed(1)
        }

        let name = try parseNullTerminatedUTF8(block[0..<100])
        let prefix = try parseNullTerminatedUTF8(block[345..<500])
        let rawPath = prefix.isEmpty ? name : "\(prefix)/\(name)"
        let typeflag = block[block.startIndex + 156]

        let kind: TarHeader.EntryKind
        switch typeflag {
        case 0x31: // '1' hard link
            throw AIModelPackageError.memberVerificationFailed("Archive contains hard link: \(rawPath)")
        case 0x32: // '2' symbolic link
            throw AIModelPackageError.memberVerificationFailed("Archive contains symbolic link: \(rawPath)")
        case 0x35: // '5' directory
            kind = .directory
        case 0x30, 0x00: // '0' or '\0' regular file
            kind = .file
        default:
            throw AIModelPackageError.memberVerificationFailed("Unsupported archive entry type (\(typeflag)): \(rawPath)")
        }

        let cleanPath: String
        if kind == .directory, rawPath.hasSuffix("/"), !rawPath.hasSuffix("//") {
            cleanPath = String(rawPath.dropLast())
        } else {
            cleanPath = rawPath
        }
        guard AIModelPackageDescriptor.isSafeRelativePath(cleanPath) else {
            throw AIModelPackageError.memberVerificationFailed("Unsafe archive entry path: \(rawPath)")
        }

        let size = try parseOctal(block[124..<136])
        if kind == .directory && size != 0 {
            throw AIModelPackageError.memberVerificationFailed("Directory entry has non-zero size: \(cleanPath)")
        }
        return TarHeader(path: cleanPath, kind: kind, size: size)
    }

    private static func extractEntry(
        header: TarHeader,
        from reader: SingleMemberGzipReader,
        into stagingURL: URL,
        totalFileBytes: inout UInt64,
        maxUnpackedBytes: UInt64,
        cancellation: AIModelInstallCancellation,
        writer: ChunkWriter
    ) throws {
        let parts = header.path.utf8.split(separator: 0x2F).map { String(decoding: $0, as: UTF8.self) }
        switch header.kind {
        case .directory:
            _ = try ensureSafeDirectoryChain(root: stagingURL, components: parts)
        case .file:
            let (nextTotal, overflow) = totalFileBytes.addingReportingOverflow(header.size)
            guard !overflow, nextTotal <= maxUnpackedBytes else {
                throw AIModelPackageError.memberVerificationFailed(
                    "Unpacked size exceeds catalog limit (\(maxUnpackedBytes) bytes) at \(header.path)"
                )
            }
            totalFileBytes = nextTotal
            let parentDir = try ensureSafeDirectoryChain(root: stagingURL, components: Array(parts.dropLast()))
            let fileURL = parentDir.appendingPathComponent(parts.last!, isDirectory: false)
            try streamFilePayload(
                size: header.size,
                from: reader,
                to: fileURL,
                cancellation: cancellation,
                writer: writer
            )
            let remainder = Int(header.size % UInt64(blockSize))
            if remainder != 0 {
                try reader.skipExact(blockSize - remainder)
            }
        }
    }

    private static func streamFilePayload(
        size: UInt64,
        from reader: SingleMemberGzipReader,
        to fileURL: URL,
        cancellation: AIModelInstallCancellation,
        writer: ChunkWriter
    ) throws {
        let fd = Darwin.open(fileURL.path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0o600)
        guard fd >= 0 else {
            let err = errno
            if err == EEXIST || err == ELOOP {
                throw AIModelPackageError.memberVerificationFailed("Refusing duplicate or symlink target: \(fileURL.lastPathComponent)")
            }
            throw AIModelPackageStore.mapPosixErrno(err)
        }
        var closed = false
        defer {
            if !closed { _ = Darwin.close(fd) }
        }

        var remaining = size
        while remaining > 0 {
            if cancellation.isCancelled { throw AIModelPackageError.cancelled }
            let step = Int(min(remaining, UInt64(ioChunkSize)))
            let chunk = try reader.readExact(step)
            try chunk.withUnsafeBytes { raw in
                try writer(fd, raw)
            }
            remaining -= UInt64(step)
        }

        closed = true
        if Darwin.close(fd) != 0 {
            throw AIModelPackageStore.mapPosixErrno(errno)
        }
    }

    private static func ensureSafeDirectoryChain(root: URL, components: [String]) throws -> URL {
        var current = root
        for part in components {
            current = current.appendingPathComponent(part, isDirectory: true)
            var st = stat()
            if Darwin.lstat(current.path, &st) == 0 {
                let mode = st.st_mode & S_IFMT
                guard mode == S_IFDIR else {
                    throw AIModelPackageError.memberVerificationFailed("Path component is not a directory: \(part)")
                }
            } else {
                guard errno == ENOENT else {
                    throw AIModelPackageStore.mapPosixErrno(errno)
                }
                guard Darwin.mkdir(current.path, 0o700) == 0 else {
                    throw AIModelPackageStore.mapPosixErrno(errno)
                }
            }
        }
        return current
    }

    private static func defaultWriteChunk(fd: Int32, raw: UnsafeRawBufferPointer) throws {
        guard let base = raw.baseAddress, raw.count > 0 else { return }
        var offset = 0
        while offset < raw.count {
            let written = Darwin.write(fd, base.advanced(by: offset), raw.count - offset)
            if written < 0 {
                let err = errno
                if err == EINTR { continue }
                throw AIModelPackageStore.mapPosixErrno(err)
            }
            guard written > 0 else {
                throw AIModelPackageError.diskFull
            }
            offset += written
        }
    }

    private static func isAllZero(_ data: Data) -> Bool {
        data.allSatisfy { $0 == 0 }
    }

    private static func parseNullTerminatedUTF8(_ slice: Data.SubSequence) throws -> String {
        let prefixBytes = slice.prefix { $0 != 0 }
        guard let text = String(bytes: prefixBytes, encoding: .utf8) else {
            throw AIModelPackageError.memberVerificationFailed("Non-UTF8 path in tar header")
        }
        return text
    }

    private static func parseOctal(_ slice: Data.SubSequence) throws -> UInt64 {
        var idx = slice.startIndex
        while idx < slice.endIndex && (slice[idx] == 0x20 || slice[idx] == 0x00) {
            if slice[idx] == 0x00 { return 0 }
            idx = slice.index(after: idx)
        }
        var value: UInt64 = 0
        var sawDigit = false
        while idx < slice.endIndex {
            let byte = slice[idx]
            if byte == 0x00 || byte == 0x20 { break }
            guard byte >= 0x30 && byte <= 0x37 else {
                throw AIModelPackageError.archiveExtractionFailed(1)
            }
            sawDigit = true
            let (shifted, ov1) = value.multipliedReportingOverflow(by: 8)
            let (added, ov2) = shifted.addingReportingOverflow(UInt64(byte - 0x30))
            guard !ov1, !ov2 else {
                throw AIModelPackageError.archiveExtractionFailed(1)
            }
            value = added
            idx = slice.index(after: idx)
        }
        while idx < slice.endIndex {
            let byte = slice[idx]
            guard byte == 0x00 || byte == 0x20 else {
                throw AIModelPackageError.archiveExtractionFailed(1)
            }
            idx = slice.index(after: idx)
        }
        guard sawDigit else {
            throw AIModelPackageError.archiveExtractionFailed(1)
        }
        return value
    }
}

private final class SingleMemberGzipReader {
    private let handle: FileHandle
    private let maxOutputBytes: UInt64
    private let cancellation: AIModelInstallCancellation
    private var stream = z_stream()
    private var initialized = false
    private var streamEnded = false
    private var inputBuffer = Data()
    private var inputOffset = 0
    private var outputBuffer = Data()
    private var outputOffset = 0
    private var totalOutputBytes: UInt64 = 0

    init(url: URL, maxOutputBytes: UInt64, cancellation: AIModelInstallCancellation) throws {
        do {
            self.handle = try FileHandle(forReadingFrom: url)
        } catch {
            throw AIModelPackageStore.mapFileSystemError(error)
        }
        self.maxOutputBytes = maxOutputBytes
        self.cancellation = cancellation
        let rc = inflateInit2_(&stream, 16 + MAX_WBITS, ZLIB_VERSION, Int32(MemoryLayout<z_stream>.size))
        guard rc == Z_OK else {
            try? handle.close()
            throw AIModelPackageError.archiveExtractionFailed(rc)
        }
        self.initialized = true
    }

    deinit { close() }

    func close() {
        if initialized {
            inflateEnd(&stream)
            initialized = false
        }
        try? handle.close()
    }

    func readTarBlock() throws -> Data? {
        let data = try readUpTo(512)
        if data.isEmpty { return nil }
        guard data.count == 512 else {
            throw AIModelPackageError.archiveExtractionFailed(1)
        }
        return data
    }

    func readExact(_ count: Int) throws -> Data {
        let data = try readUpTo(count)
        guard data.count == count else {
            throw AIModelPackageError.archiveExtractionFailed(1)
        }
        return data
    }

    func skipExact(_ count: Int) throws {
        var left = count
        while left > 0 {
            let step = min(left, 16 * 1024)
            _ = try readExact(step)
            left -= step
        }
    }

    private func readUpTo(_ requested: Int) throws -> Data {
        guard requested > 0 else { return Data() }
        var out = Data()
        out.reserveCapacity(min(requested, 64 * 1024))

        while out.count < requested {
            if cancellation.isCancelled { throw AIModelPackageError.cancelled }
            let buffered = outputBuffer.count - outputOffset
            if buffered > 0 {
                let take = min(buffered, requested - out.count)
                out.append(outputBuffer[outputOffset..<(outputOffset + take)])
                outputOffset += take
                if outputOffset == outputBuffer.count {
                    outputBuffer.removeAll(keepingCapacity: true)
                    outputOffset = 0
                }
                continue
            }
            if streamEnded { break }
            try pumpInflate()
        }
        return out
    }

    private func pumpInflate() throws {
        if inputOffset >= inputBuffer.count {
            let nextChunk: Data?
            do {
                nextChunk = try autoreleasepool { try handle.read(upToCount: 64 * 1024) }
            } catch {
                throw AIModelPackageStore.mapFileSystemError(error)
            }
            guard let chunk = nextChunk, !chunk.isEmpty else {
                throw AIModelPackageError.archiveExtractionFailed(1)
            }
            inputBuffer = chunk
            inputOffset = 0
        }

        var scratch = [UInt8](repeating: 0, count: 64 * 1024)
        let inRemaining = inputBuffer.count - inputOffset
        var consumed = 0
        var produced = 0
        var inflateRC: Int32 = Z_OK

        inputBuffer.withUnsafeBytes { rawIn in
            scratch.withUnsafeMutableBytes { rawOut in
                stream.next_in = UnsafeMutablePointer(mutating: rawIn.bindMemory(to: Bytef.self).baseAddress!.advanced(by: inputOffset))
                stream.avail_in = uInt(inRemaining)
                stream.next_out = rawOut.bindMemory(to: Bytef.self).baseAddress!
                stream.avail_out = uInt(rawOut.count)
                inflateRC = zlib.inflate(&stream, Z_NO_FLUSH)
                consumed = inRemaining - Int(stream.avail_in)
                produced = rawOut.count - Int(stream.avail_out)
            }
        }
        inputOffset += consumed

        if inflateRC != Z_OK && inflateRC != Z_STREAM_END {
            throw AIModelPackageError.archiveExtractionFailed(inflateRC)
        }
        if produced > 0 {
            let (nextTotal, overflow) = totalOutputBytes.addingReportingOverflow(UInt64(produced))
            if overflow || nextTotal > maxOutputBytes {
                throw AIModelPackageError.memberVerificationFailed("Decompressed tar exceeds catalog size bounds")
            }
            totalOutputBytes = nextTotal
            outputBuffer = Data(scratch[0..<produced])
            outputOffset = 0
        }
        if inflateRC == Z_STREAM_END {
            try verifyNoTrailingCompressedBytes()
            streamEnded = true
        } else if consumed == 0 && produced == 0 {
            throw AIModelPackageError.archiveExtractionFailed(1)
        }
    }

    private func verifyNoTrailingCompressedBytes() throws {
        if inputOffset < inputBuffer.count {
            throw AIModelPackageError.memberVerificationFailed("Multiple gzip members or trailing bytes are not allowed")
        }
        let extra: Data?
        do {
            extra = try handle.read(upToCount: 2)
        } catch {
            throw AIModelPackageStore.mapFileSystemError(error)
        }
        if let extra, !extra.isEmpty {
            throw AIModelPackageError.memberVerificationFailed("Multiple gzip members or trailing bytes are not allowed")
        }
    }
}
