#include "tests/test_harness.h"

#include "domain/effects/raster_mask_codec.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_raster_mask.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#define CHECK(condition, message) rawlab::test::check((condition), (message), __FILE__, __LINE__)
#define REQUIRE(condition, message) rawlab::test::require((condition), (message), __FILE__, __LINE__)

namespace {

using namespace sony2fuji;

// 这些 data 由 Python zlib + base64 生成，不经过被测编码器。
constexpr const char* k2x1 = "eNpj+A8AAQEBAA==";       // 0 255
constexpr const char* k4x3 = "eNpjEFQy1rD0ig5ILGoGAA4CAxM=";

std::vector<uint8_t> noisePixels(size_t count, uint32_t seed) {
    std::vector<uint8_t> out(count);
    uint32_t state = seed;
    for (auto& value : out) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        value = static_cast<uint8_t>(state >> 11);
    }
    return out;
}

RasterMask makeRaster(uint32_t width, uint32_t height, const std::string& data, const std::string& source = {}) {
    RasterMask mask;
    const char* error = nullptr;
    mask.image = decodeRasterMask(width, height, data, &error);
    REQUIRE(mask.image != nullptr, std::string("decode fixture: ") + (error ? error : ""));
    mask.source = source;
    return mask;
}

std::string encode(const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height) {
    std::string data;
    REQUIRE(encodeRasterMask(pixels.data(), width, height, width, data) == RasterMaskEncodeStatus::Ok, "encode mask");
    return data;
}

void testCodec() {
    const auto image = makeRaster(4, 3, k4x3).image;
    CHECK((image->pixels == std::vector<uint8_t>{0, 17, 34, 51, 40, 57, 74, 91, 80, 97, 114, 131}),
          "decoded rows must be top-down and row-major");

    const auto rejects = [](uint32_t width, uint32_t height, const std::string& data) {
        const char* error = nullptr;
        return decodeRasterMask(width, height, data, &error) == nullptr && error != nullptr;
    };
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAAA="), "bytes after the zlib stream must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEB"), "a truncated zlib stream must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAQ=="), "a wrong checksum must be rejected");
    CHECK(rejects(2, 1, "Y/gPAA=="), "raw deflate without the zlib header must be rejected");
    CHECK(rejects(2, 1, "ePkBAQEAY/gPAAEBAQA="), "a preset dictionary must be rejected");
    CHECK(rejects(3, 1, k2x1) && rejects(1, 1, k2x1), "inflated length must equal width*height");
    CHECK(rejects(2, 1, ""), "empty data must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAA"), "missing padding must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAB=="), "non-zero padding bits must be rejected");
    CHECK(rejects(2, 1, "eNpj-A8AAQEBAA=="), "the URL-safe alphabet must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8A AQEBAA="), "whitespace must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAA==eNpj"), "padding inside data must be rejected");
    CHECK(rejects(0, 1, k2x1) && rejects(2049, 1, k2x1) && rejects(1, 2049, k2x1), "dimensions must be in [1, 2048]");
    CHECK(rejects(2, 1, std::string(kRasterMaskMaxDataChars + 4u, 'A')), "data over the limit must be rejected");

    const std::string zeros = encode(std::vector<uint8_t>(2048u * 2048u), 2048, 2048);
    CHECK(rejects(1, 1, zeros) && rejects(2048, 2047, zeros), "a stream larger than the declared size must be rejected");
}

void testCAbi() {
    const std::vector<uint8_t> padded = {1, 2, 3, 99, 4, 5, 6, 99};
    char* data = nullptr;
    REQUIRE(sony2fuji_raster_mask_encode(padded.data(), 3, 2, 4, &data) == SONY2FUJI_STATUS_OK && data, "encode with stride");
    std::vector<uint8_t> out(7, 0xEE);
    CHECK(sony2fuji_raster_mask_decode(data, 3, 2, out.data(), 6) == SONY2FUJI_STATUS_OK, "decode encoded data");
    CHECK((out == std::vector<uint8_t>{1, 2, 3, 4, 5, 6, 0xEE}), "row padding must be dropped and out stay tightly packed");
    CHECK(sony2fuji_raster_mask_decode(data, 3, 2, out.data(), 5) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "short out buffer");
    CHECK(sony2fuji_raster_mask_decode(data, 2, 2, out.data(), 7) == SONY2FUJI_STATUS_PROCESSING_ERROR, "size mismatch");
    CHECK(sony2fuji_raster_mask_decode(nullptr, 3, 2, out.data(), 7) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "null data");
    sony2fuji_raster_mask_free(data);
    sony2fuji_raster_mask_free(nullptr);

    char* failed = reinterpret_cast<char*>(1);
    CHECK(sony2fuji_raster_mask_encode(padded.data(), 3, 2, 2, &failed) == SONY2FUJI_STATUS_INVALID_ARGUMENT && !failed,
          "row_bytes below width must fail and clear the output");
    failed = reinterpret_cast<char*>(1);
    const auto noise = noisePixels(512u * 512u, 7u);
    CHECK(sony2fuji_raster_mask_encode(noise.data(), 512, 512, 512, &failed) == SONY2FUJI_STATUS_UNSUPPORTED && !failed,
          "a mask that does not fit one component must be reported, not truncated");
}

}

int main() {
    try {
        testCodec();
        testCAbi();
    } catch (const std::exception& error) {
        std::cerr << "raster_mask_tests aborted: " << error.what() << '\n';
        return 1;
    }
    std::cout << "raster_mask_tests: " << rawlab::test::checkCount() << " checks, "
              << rawlab::test::failureCount() << " failures\n";
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
