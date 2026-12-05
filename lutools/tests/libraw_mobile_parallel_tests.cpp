#include "test_harness.h"
#include "core/cpu_executor.h"
#include <libraw/libraw.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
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

template <typename Runner>
uint64_t runWithMode(int maxThreads, bool useCpuExecutorHook, Runner&& fn) {
    rawlab_libraw_set_parallel_for(useCpuExecutorHook ? &sony2fuji::CpuExecutor::parallelForC : nullptr);
    sony2fuji::CpuExecutor::ScopedMaxThreads scope(maxThreads);
    rawlab_libraw_set_max_threads(maxThreads);
    const uint64_t result = fn();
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

    } catch (LibRaw_exceptions err) {
        std::cerr << "FAIL libraw_mobile_parallel: LibRaw_exceptions=" << static_cast<int>(err) << '\n';
        return 1;
    } catch (const std::exception& err) {
        std::cerr << "FAIL libraw_mobile_parallel: " << err.what() << '\n';
        return 1;
    }
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
