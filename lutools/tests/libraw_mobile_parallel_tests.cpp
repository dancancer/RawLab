#include "test_harness.h"
#include "base/cpu_executor.h"
#include <libraw/libraw.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using rawlab::test::checkPass;

namespace {

class SyntheticMosaicRaw : public LibRaw {
public:
    enum class Pattern {
        Bayer,
        XTrans,
    };

    SyntheticMosaicRaw(int width, int height, Pattern pattern, bool clipped) {
        imgdata.sizes.width = imgdata.sizes.iwidth = width;
        imgdata.sizes.height = imgdata.sizes.iheight = height;
        imgdata.idata.colors = 3;
        imgdata.idata.cdesc[0] = 'R';
        imgdata.idata.cdesc[1] = 'G';
        imgdata.idata.cdesc[2] = 'B';
        imgdata.idata.cdesc[3] = 'G';

        if (pattern == Pattern::Bayer) {
            imgdata.idata.filters = 0x94949494U;
        } else {
            imgdata.idata.filters = 9U;
            static constexpr char kXTrans[6][6] = {
                {1, 2, 1, 1, 0, 1},
                {0, 1, 0, 2, 1, 2},
                {1, 2, 1, 1, 0, 1},
                {1, 0, 1, 1, 2, 1},
                {2, 1, 2, 0, 1, 0},
                {1, 0, 1, 1, 2, 1},
            };
            std::memcpy(imgdata.idata.xtrans, kXTrans, sizeof(kXTrans));
        }

        imgdata.color.pre_mul[0] = 1.6f;
        imgdata.color.pre_mul[1] = 1.0f;
        imgdata.color.pre_mul[2] = 1.4f;
        imgdata.color.pre_mul[3] = 1.0f;

        imgdata.image = static_cast<ushort(*)[4]>(std::calloc(size_t(width) * height, sizeof(ushort[4])));
        if (!imgdata.image) {
            throw std::bad_alloc();
        }
        uint32_t seed = 0x91e10da5U;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                seed ^= seed << 13;
                seed ^= seed >> 17;
                seed ^= seed << 5;
                const int color = fcol(y, x);
                ushort val = static_cast<ushort>(2000 + (seed & 0x7fff));
                if (clipped && ((x + y) % 5 == 0)) {
                    val = 65000;
                }
                imgdata.image[size_t(y) * width + x][color] = val;
            }
        }
    }

    void runAhd() { ahd_interpolate(); }
    void runDht() { dht_interpolate(); }
    void runDcb(int fbddMode) {
        if (fbddMode > 0) fbdd(fbddMode);
        dcb(1, 1);
    }
    void runXtrans() { xtrans_interpolate(3); }
    void runBlendHighlights() {
        ahd_interpolate();
        blend_highlights();
    }

    uint64_t hashImage() const {
        uint64_t hash = UINT64_C(14695981039346656037);
        const size_t count = size_t(imgdata.sizes.width) * imgdata.sizes.height;
        for (size_t i = 0; i < count; ++i) {
            for (int c = 0; c < imgdata.idata.colors; ++c) {
                hash = (hash ^ (imgdata.image[i][c] & 0xffU)) * UINT64_C(1099511628211);
                hash = (hash ^ (imgdata.image[i][c] >> 8U)) * UINT64_C(1099511628211);
            }
        }
        return hash;
    }
};

struct Raw2ImageDigest {
    uint64_t pixelHash = 0;
    int dataMaximum = 0;
    int iwidth = 0;
    int iheight = 0;

    bool operator==(const Raw2ImageDigest& other) const {
        return pixelHash == other.pixelHash &&
               dataMaximum == other.dataMaximum &&
               iwidth == other.iwidth &&
               iheight == other.iheight;
    }
};

class SyntheticRaw2Image : public LibRaw {
public:
    enum class Mode {
        XTrans,
        Bayer,
        FujiSuperCcdLayout1,
        FujiSuperCcdLayout0,
    };

    static constexpr unsigned kBaseBlack = 512U;
    static constexpr std::array<unsigned, 4> kChannelBlackOffset = {10U, 20U, 30U, 20U};

    SyntheticRaw2Image(Mode mode, int rawWidth, int rawHeight,
                       int leftMargin, int topMargin,
                       int width, int height,
                       bool halfSize, int fujiWidth = 0)
        : mode_(mode),
          rawWidth_(rawWidth),
          rawHeight_(rawHeight),
          leftMargin_(leftMargin),
          topMargin_(topMargin),
          width_(width),
          height_(height),
          halfSize_(halfSize),
          rawStorage_(size_t(rawWidth) * size_t(rawHeight), 0) {
        auto& sizes = imgdata.rawdata.sizes;
        sizes.raw_width = static_cast<ushort>(rawWidth);
        sizes.raw_height = static_cast<ushort>(rawHeight);
        sizes.width = static_cast<ushort>(width);
        sizes.height = static_cast<ushort>(height);
        sizes.top_margin = static_cast<ushort>(topMargin);
        sizes.left_margin = static_cast<ushort>(leftMargin);
        sizes.iwidth = static_cast<ushort>(width);
        sizes.iheight = static_cast<ushort>(height);
        sizes.raw_pitch = static_cast<unsigned>(size_t(rawWidth) * sizeof(ushort));
        sizes.flip = 0;

        auto& iparams = imgdata.rawdata.iparams;
        iparams.colors = 3;
        iparams.cdesc[0] = 'R';
        iparams.cdesc[1] = 'G';
        iparams.cdesc[2] = 'B';
        iparams.cdesc[3] = 'G';
        if (mode == Mode::XTrans) {
            iparams.filters = 9U;
            static constexpr char kXTrans[6][6] = {
                {1, 2, 1, 1, 0, 1},
                {0, 1, 0, 2, 1, 2},
                {1, 2, 1, 1, 0, 1},
                {1, 0, 1, 1, 2, 1},
                {2, 1, 2, 0, 1, 0},
                {1, 0, 1, 1, 2, 1},
            };
            std::memcpy(iparams.xtrans, kXTrans, sizeof(kXTrans));
        } else {
            iparams.filters = 0x94949494U;
        }

        auto& color = imgdata.rawdata.color;
        color.maximum = 65535U;
        color.black = kBaseBlack;
        for (int c = 0; c < 4; ++c) {
            color.cblack[c] = kChannelBlackOffset[c];
        }

        imgdata.rawdata.ioparams.fuji_width = static_cast<ushort>(fujiWidth);
        if (mode == Mode::FujiSuperCcdLayout1) {
            libraw_internal_data.unpacker_data.fuji_layout = 1;
        } else {
            libraw_internal_data.unpacker_data.fuji_layout = 0;
        }

        // Fill deterministic values where adjacent rows (2k, 2k+1) strongly differ
        // so any parallel overwrite race on shared half-size pixels changes the hash.
        uint32_t seed = 0x243f6a88U;
        for (int y = 0; y < rawHeight; ++y) {
            for (int x = 0; x < rawWidth; ++x) {
                seed ^= seed << 13;
                seed ^= seed >> 17;
                seed ^= seed << 5;
                const uint32_t rowBias = (y & 1) ? 17000U : 3000U;
                const uint32_t val = (y == topMargin && x == leftMargin)
                    ? 200U  // Exercise below-black clamping to 0.
                    : (rowBias + (seed & 0x3fffU));
                rawStorage_[size_t(y) * size_t(rawWidth) + size_t(x)] = static_cast<ushort>(val);
            }
        }

        imgdata.rawdata.raw_image = rawStorage_.data();
        imgdata.params.half_size = halfSize ? 1 : 0;
        imgdata.progress_flags = LIBRAW_PROGRESS_START | LIBRAW_PROGRESS_OPEN |
                                 LIBRAW_PROGRESS_IDENTIFY | LIBRAW_PROGRESS_SIZE_ADJUST |
                                 LIBRAW_PROGRESS_LOAD_RAW;
    }

    ~SyntheticRaw2Image() override {
        imgdata.rawdata.raw_image = nullptr;
    }

    Raw2ImageDigest runRaw2Image() {
        const int rc = raw2image_ex(1);
        if (rc != LIBRAW_SUCCESS) {
            throw std::runtime_error("raw2image_ex(1) failed with rc=" + std::to_string(rc));
        }
        return digestCurrentImage();
    }

    Raw2ImageDigest computeSequentialCopyBayerOracle() {
        const int shrink = halfSize_ ? 1 : 0;
        const int iwidth = (width_ + shrink) >> shrink;
        const int iheight = (height_ + shrink) >> shrink;
        const int maxHeight = std::min(height_, rawHeight_ - topMargin_);
        const int maxWidth = std::min(width_, rawWidth_ - leftMargin_);
        std::vector<std::array<ushort, 4>> ref(size_t(iwidth) * size_t(iheight), {0, 0, 0, 0});
        unsigned short cblack[4];
        for (int c = 0; c < 4; ++c) {
            cblack[c] = static_cast<unsigned short>(kBaseBlack + kChannelBlackOffset[c]);
        }
        unsigned short dmax = 0;
        for (int row = 0; row < maxHeight; ++row) {
            for (int col = 0; col < maxWidth; ++col) {
                unsigned short val = rawStorage_[size_t(row + topMargin_) * size_t(rawWidth_) +
                                                 size_t(col + leftMargin_)];
                const int cc = fcol(row, col);
                if (val > cblack[cc]) {
                    val = static_cast<unsigned short>(val - cblack[cc]);
                    if (val > dmax) {
                        dmax = val;
                    }
                } else {
                    val = 0;
                }
                ref[size_t(row >> shrink) * size_t(iwidth) + size_t(col >> shrink)][cc] = val;
            }
        }
        uint64_t hash = UINT64_C(14695981039346656037);
        for (const auto& px : ref) {
            for (int c = 0; c < 4; ++c) {
                hash = (hash ^ (px[c] & 0xffU)) * UINT64_C(1099511628211);
                hash = (hash ^ (px[c] >> 8U)) * UINT64_C(1099511628211);
            }
        }
        return Raw2ImageDigest{hash, static_cast<int>(dmax), iwidth, iheight};
    }

private:
    Raw2ImageDigest digestCurrentImage() const {
        uint64_t hash = UINT64_C(14695981039346656037);
        const size_t count = size_t(imgdata.sizes.iwidth) * size_t(imgdata.sizes.iheight);
        for (size_t i = 0; i < count; ++i) {
            for (int c = 0; c < 4; ++c) {
                hash = (hash ^ (imgdata.image[i][c] & 0xffU)) * UINT64_C(1099511628211);
                hash = (hash ^ (imgdata.image[i][c] >> 8U)) * UINT64_C(1099511628211);
            }
        }
        return Raw2ImageDigest{
            hash,
            static_cast<int>(imgdata.color.data_maximum),
            static_cast<int>(imgdata.sizes.iwidth),
            static_cast<int>(imgdata.sizes.iheight),
        };
    }

    Mode mode_;
    int rawWidth_;
    int rawHeight_;
    int leftMargin_;
    int topMargin_;
    int width_;
    int height_;
    bool halfSize_;
    std::vector<ushort> rawStorage_;
};

template <typename Runner>
auto runWithMode(int maxThreads, bool useCpuExecutorHook, Runner&& fn) {
    rawlab_libraw_set_parallel_for(useCpuExecutorHook ? &sony2fuji::CpuExecutor::parallelForC : nullptr);
    sony2fuji::CpuExecutor::ScopedMaxThreads scope(maxThreads);
    rawlab_libraw_set_max_threads(maxThreads);
    const auto result = fn();
    rawlab_libraw_set_parallel_for(nullptr);
    rawlab_libraw_set_max_threads(0);
    return result;
}

} // namespace

int main() {
    rawlab::test::resetFailures();
    try {
        // Test unaligned dimensions (257x263) across every mobile-parallelized LibRaw path.
        constexpr int kW = 257;
        constexpr int kH = 263;

        const auto verifyAlgorithm = [&](const char* label, auto&& exec) {
            const uint64_t st = runWithMode(1, false, exec);
            const uint64_t mtStandalone = runWithMode(4, false, exec);
            const uint64_t mtExecutor = runWithMode(4, true, exec);
            checkPass(st == mtStandalone && st == mtExecutor, label);
        };

        verifyAlgorithm("AHD interpolation deterministic across 1-thread, LibRaw pool, and CpuExecutor", [&]() {
            SyntheticMosaicRaw raw(521, 527, SyntheticMosaicRaw::Pattern::Bayer, false);
            raw.runAhd();
            return raw.hashImage();
        });

        verifyAlgorithm("DHT interpolation deterministic across 1-thread, LibRaw pool, and CpuExecutor", [&]() {
            SyntheticMosaicRaw raw(kW, kH, SyntheticMosaicRaw::Pattern::Bayer, false);
            raw.runDht();
            return raw.hashImage();
        });

        verifyAlgorithm("FBDD=2 + DCB demosaic deterministic across 1-thread, LibRaw pool, and CpuExecutor", [&]() {
            SyntheticMosaicRaw raw(kW, kH, SyntheticMosaicRaw::Pattern::Bayer, false);
            raw.runDcb(2);
            return raw.hashImage();
        });

        verifyAlgorithm("X-Trans interpolation deterministic across 1-thread, LibRaw pool, and CpuExecutor", [&]() {
            SyntheticMosaicRaw raw(515, 1027, SyntheticMosaicRaw::Pattern::XTrans, false);
            raw.runXtrans();
            return raw.hashImage();
        });

        verifyAlgorithm("blend_highlights deterministic across 1-thread, LibRaw pool, and CpuExecutor", [&]() {
            SyntheticMosaicRaw raw(kW, kH, SyntheticMosaicRaw::Pattern::Bayer, true);
            raw.runBlendHighlights();
            return raw.hashImage();
        });

        // Verify AHD cancellation callback propagation under multi-threaded CpuExecutor.
        bool cancelled = false;
        runWithMode(4, true, [&]() {
            SyntheticMosaicRaw raw(513, 517, SyntheticMosaicRaw::Pattern::Bayer, false);
            raw.set_progress_handler(
                [](void*, LibRaw_progress, int, int) -> int { return 1; },
                nullptr);
            try {
                raw.runAhd();
            } catch (LibRaw_exceptions err) {
                cancelled = (err == LIBRAW_EXCEPTION_CANCELLED_BY_CALLBACK);
            }
            return uint64_t{0};
        });
        checkPass(cancelled, "AHD parallel path honors progress cancellation callback");

        const auto verifyCopyBayer = [&](const char* label,
                                         SyntheticRaw2Image::Mode mode,
                                         int rawW, int rawH,
                                         int leftM, int topM,
                                         int w, int h,
                                         bool halfSize,
                                         int repeatCount) {
            Raw2ImageDigest oracle{};
            const Raw2ImageDigest st = runWithMode(1, false, [&]() {
                SyntheticRaw2Image raw(mode, rawW, rawH, leftM, topM, w, h, halfSize);
                const Raw2ImageDigest digest = raw.runRaw2Image();
                oracle = raw.computeSequentialCopyBayerOracle();
                return digest;
            });
            bool ok = (st == oracle);
            for (int iter = 0; ok && iter < repeatCount; ++iter) {
                const Raw2ImageDigest mtStandalone = runWithMode(4, false, [&]() {
                    SyntheticRaw2Image raw(mode, rawW, rawH, leftM, topM, w, h, halfSize);
                    return raw.runRaw2Image();
                });
                const Raw2ImageDigest mtExecutor = runWithMode(4, true, [&]() {
                    SyntheticRaw2Image raw(mode, rawW, rawH, leftM, topM, w, h, halfSize);
                    return raw.runRaw2Image();
                });
                if (!(mtStandalone == oracle && mtExecutor == oracle)) {
                    ok = false;
                }
            }
            checkPass(ok, label);
        };

        verifyCopyBayer(
            "copy_bayer X-Trans half-size (odd dims + margins) matches sequential oracle across 16x multi-thread runs",
            SyntheticRaw2Image::Mode::XTrans,
            1044, 1045, 6, 5, 1025, 1027, true, 16);

        verifyCopyBayer(
            "copy_bayer X-Trans full-size (odd dims + margins) matches sequential oracle across threads",
            SyntheticRaw2Image::Mode::XTrans,
            528, 531, 6, 5, 515, 517, false, 4);

        verifyCopyBayer(
            "copy_bayer Bayer half-size (odd dims + margins) matches sequential oracle across threads",
            SyntheticRaw2Image::Mode::Bayer,
            528, 531, 6, 5, 515, 517, true, 8);

        verifyCopyBayer(
            "copy_bayer Bayer full-size (odd dims + margins) matches sequential oracle across threads",
            SyntheticRaw2Image::Mode::Bayer,
            528, 531, 6, 5, 515, 517, false, 4);

        const auto verifyCopyFuji = [&](const char* label,
                                        SyntheticRaw2Image::Mode mode,
                                        int rawW, int rawH,
                                        int leftM, int topM,
                                        int w, int h,
                                        bool halfSize,
                                        int fujiWidth,
                                        int repeatCount) {
            const Raw2ImageDigest st = runWithMode(1, false, [&]() {
                SyntheticRaw2Image raw(mode, rawW, rawH, leftM, topM, w, h, halfSize, fujiWidth);
                return raw.runRaw2Image();
            });
            bool ok = (st.dataMaximum > 0 && st.iwidth > 0 && st.iheight > 0);
            for (int iter = 0; ok && iter < repeatCount; ++iter) {
                const Raw2ImageDigest mtStandalone = runWithMode(4, false, [&]() {
                    SyntheticRaw2Image raw(mode, rawW, rawH, leftM, topM, w, h, halfSize, fujiWidth);
                    return raw.runRaw2Image();
                });
                const Raw2ImageDigest mtExecutor = runWithMode(4, true, [&]() {
                    SyntheticRaw2Image raw(mode, rawW, rawH, leftM, topM, w, h, halfSize, fujiWidth);
                    return raw.runRaw2Image();
                });
                if (!(mtStandalone == st && mtExecutor == st)) {
                    ok = false;
                }
            }
            checkPass(ok, label);
        };

        verifyCopyFuji(
            "copy_fuji_uncropped layout=1 half-size deterministic across 1-thread, LibRaw pool, and CpuExecutor",
            SyntheticRaw2Image::Mode::FujiSuperCcdLayout1,
            270, 528, 4, 4, 516, 516, true, 256, 8);

        verifyCopyFuji(
            "copy_fuji_uncropped layout=1 full-size deterministic across 1-thread, LibRaw pool, and CpuExecutor",
            SyntheticRaw2Image::Mode::FujiSuperCcdLayout1,
            270, 528, 4, 4, 516, 516, false, 256, 4);

        verifyCopyFuji(
            "copy_fuji_uncropped layout=0 half-size deterministic across 1-thread, LibRaw pool, and CpuExecutor",
            SyntheticRaw2Image::Mode::FujiSuperCcdLayout0,
            270, 272, 4, 4, 400, 400, true, 128, 8);

        verifyCopyFuji(
            "copy_fuji_uncropped layout=0 full-size deterministic across 1-thread, LibRaw pool, and CpuExecutor",
            SyntheticRaw2Image::Mode::FujiSuperCcdLayout0,
            270, 272, 4, 4, 400, 400, false, 128, 4);

    } catch (LibRaw_exceptions err) {
        std::cerr << "FAIL libraw_mobile_parallel: LibRaw_exceptions=" << static_cast<int>(err) << '\n';
        return 1;
    } catch (const std::exception& err) {
        std::cerr << "FAIL libraw_mobile_parallel: " << err.what() << '\n';
        return 1;
    }
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
