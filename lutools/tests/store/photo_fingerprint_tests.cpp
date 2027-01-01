#include "base/blake2b.h"
#include "platform/photo_fingerprint.h"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

using sony2fuji::hash::Blake2b;
using sony2fuji::hash::blake2b128Hex;
using sony2fuji::hash::blake2bHex;
using sony2fuji::platform::PhotoFingerprintStatus;
using sony2fuji::platform::atomicWriteBytes;
using sony2fuji::platform::clearPhotoFingerprintCacheForTesting;
using sony2fuji::platform::computePhotoContentFingerprintFromMemory;
using sony2fuji::platform::getOrComputePhotoFileFingerprint;
using sony2fuji::platform::lookupCachedPhotoFingerprint;
using sony2fuji::platform::pathFromUtf8;
using sony2fuji::platform::pathToUtf8;
using sony2fuji::platform::photoFingerprintBytesReadForTesting;
using sony2fuji::platform::photoFingerprintCacheSizeForTesting;
using sony2fuji::platform::resetPhotoFingerprintIoCountersForTesting;
using sony2fuji::platform::setCloudOnlyTestPredicateForTesting;
using sony2fuji::platform::setMidReadHookForTesting;
using sony2fuji::platform::setPhotoFingerprintCacheLimitForTesting;

struct TempDirGuard {
    std::filesystem::path dir;
    explicit TempDirGuard(const std::string& tag) {
        const auto base = std::filesystem::temp_directory_path();
        const auto stamp = std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        dir = base / pathFromUtf8(tag + "-" + stamp);
        std::filesystem::create_directories(dir);
    }
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

std::string makeDeterministicBytes(size_t n, uint32_t seed) {
    uint32_t x = seed;
    std::string out(n, '\0');
    for (size_t i = 0; i < n; ++i) {
        x ^= (x << 13);
        x ^= (x >> 17);
        x ^= (x << 5);
        out[i] = static_cast<char>(x & 0xFFu);
    }
    return out;
}

// 对照 RFC 7693 标准向量与 Python hashlib.blake2b 分块边界向量。
void testRfc7693AndStreamingBoundaries() {
    assert(blake2bHex("", 0, 64) ==
           "786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419"
           "d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce");
    assert(blake2bHex("abc", 3, 64) ==
           "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d1"
           "7d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923");

    assert(blake2b128Hex("", 0) == "cae66941d9efbd404e4d88758ea67670");
    assert(blake2b128Hex("abc", 3) == "cf4ab791c62b8d2b2109c90275287816");

    const std::string b128 = makeDeterministicBytes(128, 7u);
    const std::string b129 = makeDeterministicBytes(129, 7u);
    const std::string b256 = makeDeterministicBytes(256, 7u);
    assert(blake2b128Hex(b128.data(), b128.size()) == "b748871ae5dd4e9c0b8e8648e2c2f205");
    assert(blake2b128Hex(b129.data(), b129.size()) == "af1b9407e52b1cfb547ebfb44d9e826d");
    assert(blake2b128Hex(b256.data(), b256.size()) == "04ca232a3a4f12fc42c9c8baf2f2ca2e");

    // 按不同切块大小（1、7、64、128、129 字节）流式喂入，结果必须与单次计算完全一致。
    const std::string payload = makeDeterministicBytes(513, 42u);
    const std::string expected = blake2b128Hex(payload.data(), payload.size());
    for (const size_t step : {size_t(1), size_t(7), size_t(64), size_t(128), size_t(129)}) {
        Blake2b stream(16u);
        size_t pos = 0u;
        while (pos < payload.size()) {
            const size_t chunk = std::min(step, payload.size() - pos);
            stream.update(payload.data() + pos, chunk);
            pos += chunk;
        }
        assert(stream.finish() == expected);
    }
}

// 对照 Python hashlib.blake2b(digest_size=16) 的 RawLab Photos 采样指纹向量。
void testPhotoSamplingVectorsAndEqualSizeRaws() {
    TempDirGuard guard("rawlab-fp-vectors");
    clearPhotoFingerprintCacheForTesting();

    struct VectorCase {
        size_t size;
        const char* expectedHex;
        uint64_t expectedReadBytes;
    };
    const VectorCase cases[] = {
        {0u, "fcdf3ecfe876539956eb77f17f503ac1", 0u},
        {5u, "35b275c73dd976c72da1def5533ec23b", 5u},
        {65536u, "2de350df91f516ba51e7ae09af2fa8d3", 65536u},
        {262144u, "a09143cb1fa4dd37e3268eb98fa7aaf6", 262144u},
        {262145u, "c12554db4d55edb2a006269d94fdc3b6", 196608u},
        {262146u, "69d4a3fb9ac23e75e47bb86a00644774", 196608u},
        {1048576u, "c91c9c46d3ce9e5bf00efdc9f331f08e", 196608u},
    };

    for (const auto& tc : cases) {
        const std::string data = makeDeterministicBytes(tc.size, tc.size > 0u ? 0x12345678u : 1u);
        assert(computePhotoContentFingerprintFromMemory(data.data(), data.size()) == tc.expectedHex);

        const auto filePath = guard.dir / pathFromUtf8("sample-" + std::to_string(tc.size) + ".bin");
        atomicWriteBytes(filePath, data);

        clearPhotoFingerprintCacheForTesting();
        resetPhotoFingerprintIoCountersForTesting();
        const auto res = getOrComputePhotoFileFingerprint(filePath, true);
        assert(res.status == PhotoFingerprintStatus::Ok);
        assert(!res.fromCache);
        assert(res.stamp.fileSize == tc.size);
        assert(res.fingerprintHex == tc.expectedHex);
        assert(photoFingerprintBytesReadForTesting() == tc.expectedReadBytes);
    }

    // 两张等大小（1 MiB）未压缩 RAW：前 64 KiB 文件头完全一致，中段或尾段不同，指纹必须不同。
    std::string rawA = makeDeterministicBytes(1048576u, 99u);
    std::string rawB = rawA;
    rawB[(1048576u - 65536u) / 2u + 100u] ^= 0x5Au;
    std::string rawC = rawA;
    rawC[1048576u - 1u] ^= 0x33u;

    const auto pathA = guard.dir / pathFromUtf8("DSC0001.ARW");
    const auto pathB = guard.dir / pathFromUtf8("DSC0002.ARW");
    const auto pathC = guard.dir / pathFromUtf8("DSC0003.ARW");
    atomicWriteBytes(pathA, rawA);
    atomicWriteBytes(pathB, rawB);
    atomicWriteBytes(pathC, rawC);

    const auto fpA = getOrComputePhotoFileFingerprint(pathA, true);
    const auto fpB = getOrComputePhotoFileFingerprint(pathB, true);
    const auto fpC = getOrComputePhotoFileFingerprint(pathC, true);
    assert(fpA.status == PhotoFingerprintStatus::Ok);
    assert(fpB.status == PhotoFingerprintStatus::Ok);
    assert(fpC.status == PhotoFingerprintStatus::Ok);
    assert(fpA.fingerprintHex != fpB.fingerprintHex);
    assert(fpA.fingerprintHex != fpC.fingerprintHex);
    assert(fpB.fingerprintHex != fpC.fingerprintHex);
}

// 单文件句柄读前读后核对：读取中途文件大小或时间变了就当没算出来，且不污染缓存。
void testSingleHandleConcurrentModificationRejection() {
    TempDirGuard guard("rawlab-fp-midread");
    clearPhotoFingerprintCacheForTesting();

    const std::string initial = makeDeterministicBytes(524288u, 777u);
    const auto photoPath = guard.dir / pathFromUtf8("changing.arw");
    atomicWriteBytes(photoPath, initial);

    setMidReadHookForTesting([&](const std::filesystem::path& target) {
        std::ofstream appendStream(target, std::ios::binary | std::ios::app);
        appendStream.write("X", 1);
        appendStream.flush();
    });

    const auto changedRes = getOrComputePhotoFileFingerprint(photoPath, true);
    setMidReadHookForTesting({});
    assert(changedRes.status == PhotoFingerprintStatus::ChangedDuringRead);
    assert(changedRes.fingerprintHex.empty());
    assert(photoFingerprintCacheSizeForTesting() == 0u);

    // 文件稳定后再次读取应成功计算。
    const auto stableRes = getOrComputePhotoFileFingerprint(photoPath, true);
    assert(stableRes.status == PhotoFingerprintStatus::Ok);
    assert(stableRes.stamp.fileSize == initial.size() + 1u);
    assert(stableRes.fingerprintHex.size() == 32u);
}

// 云盘“仅在线”文件：后台模式跳过且零字节读取，用户主动打开时照常读取。
void testCloudOnlyPlaceholderSkipAndInteractiveAllow() {
    TempDirGuard guard("rawlab-fp-cloud");
    clearPhotoFingerprintCacheForTesting();

    const std::string content = makeDeterministicBytes(300000u, 2027u);
    const auto cloudPhoto = guard.dir / pathFromUtf8("icloud_online_only.dng");
    atomicWriteBytes(cloudPhoto, content);

    setCloudOnlyTestPredicateForTesting([&](const std::filesystem::path& p) {
        return pathToUtf8(p.filename()) == "icloud_online_only.dng";
    });

    resetPhotoFingerprintIoCountersForTesting();
    const auto bgRes = getOrComputePhotoFileFingerprint(cloudPhoto, /*allowCloudDownload=*/false);
    assert(bgRes.status == PhotoFingerprintStatus::SkippedCloudOnly);
    assert(bgRes.fingerprintHex.empty());
    assert(photoFingerprintBytesReadForTesting() == 0u);

    const auto userRes = getOrComputePhotoFileFingerprint(cloudPhoto, /*allowCloudDownload=*/true);
    setCloudOnlyTestPredicateForTesting({});
    assert(userRes.status == PhotoFingerprintStatus::Ok);
    assert(userRes.fingerprintHex == computePhotoContentFingerprintFromMemory(content.data(), content.size()));
    assert(photoFingerprintBytesReadForTesting() == 196608u);
}

// 进程内 LRU 缓存、零读盘二次命中、奇数生僻 CJK + Emoji 路径与容量淘汰。
void testProcessLruCacheAndOddCjkEmojiPath() {
    TempDirGuard guard("rawlab-fp-cache");
    clearPhotoFingerprintCacheForTesting();

    const auto subDir = guard.dir / pathFromUtf8("𠀀影棚📸目录");
    std::filesystem::create_directories(subDir);
    const auto oddPhoto = subDir / pathFromUtf8("𪚥奇名🎨.ARW");
    const std::string content = makeDeterministicBytes(320000u, 888u);
    atomicWriteBytes(oddPhoto, content);

    resetPhotoFingerprintIoCountersForTesting();
    const auto first = getOrComputePhotoFileFingerprint(oddPhoto, false);
    assert(first.status == PhotoFingerprintStatus::Ok);
    assert(!first.fromCache);
    assert(photoFingerprintBytesReadForTesting() == 196608u);

    // 同一次运行里，位置、大小、时间、文件号都没变：第二次调用和 lookup 均应 0 字节读盘命中。
    resetPhotoFingerprintIoCountersForTesting();
    const auto second = getOrComputePhotoFileFingerprint(oddPhoto, false);
    assert(second.status == PhotoFingerprintStatus::Ok);
    assert(second.fromCache);
    assert(second.fingerprintHex == first.fingerprintHex);
    assert(photoFingerprintBytesReadForTesting() == 0u);

    // 允许 1 微秒以内的 double 时间戳舍入误差命中缓存，超过 1 微秒则不命中。
    const auto hitRounded = lookupCachedPhotoFingerprint(
        first.stamp.resolvedPath,
        first.stamp.fileSize,
        first.stamp.mtimeNs + 400,
        first.stamp.posixFileNumber,
        first.stamp.winCreatedTicks,
        first.stamp.winFileId);
    assert(hitRounded.has_value() && *hitRounded == first.fingerprintHex);

    const auto missMtime = lookupCachedPhotoFingerprint(
        first.stamp.resolvedPath,
        first.stamp.fileSize,
        first.stamp.mtimeNs + 5000,
        first.stamp.posixFileNumber,
        first.stamp.winCreatedTicks,
        first.stamp.winFileId);
    assert(!missMtime.has_value());

    // 测试缓存容量上限淘汰。
    setPhotoFingerprintCacheLimitForTesting(3u);
    for (int i = 0; i < 5; ++i) {
        const auto p = subDir / pathFromUtf8("cap_" + std::to_string(i) + ".bin");
        atomicWriteBytes(p, makeDeterministicBytes(1024u, static_cast<uint32_t>(100 + i)));
        const auto r = getOrComputePhotoFileFingerprint(p, true);
        assert(r.status == PhotoFingerprintStatus::Ok);
    }
    assert(photoFingerprintCacheSizeForTesting() == 3u);
    setPhotoFingerprintCacheLimitForTesting(sony2fuji::platform::kPhotoFingerprintCacheMaxEntries);
    clearPhotoFingerprintCacheForTesting();
}

}  // namespace

int main() {
    testRfc7693AndStreamingBoundaries();
    testPhotoSamplingVectorsAndEqualSizeRaws();
    testSingleHandleConcurrentModificationRejection();
    testCloudOnlyPlaceholderSkipAndInteractiveAllow();
    testProcessLruCacheAndOddCjkEmojiPath();
    std::cout << "photo_fingerprint_tests passed\n";
    return 0;
}
