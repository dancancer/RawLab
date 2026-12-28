// 真机检查选择主体：直接调用正式的 C 接口，把蒙版写成 PGM。
// 用法：subject_mask_probe <模型根目录> <0|1|2 档位> <照片.ppm> <输出.pgm> [x0 y0 x1 y1] [--cancel-ms N | --repeat N]
#include "sony2fuji/ffi/sony2fuji_raster_mask.h"
#include "sony2fuji/ffi/sony2fuji_subject_mask.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
long elapsedMs(Clock::time_point start) {
    return static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
}

long meminfoMb(const char* key) {
    std::ifstream file("/proc/meminfo");
    std::string name, unit;
    for (long value = 0; file >> name >> value;) {
        if (name == key) return value / 1024;
        std::getline(file, unit);
    }
    return 0;
}

struct Cancel {
    Clock::time_point start = Clock::now();
    long afterMs = -1;
};
int32_t isCancelled(void* context) {
    const auto& cancel = *static_cast<const Cancel*>(context);
    return cancel.afterMs >= 0 && elapsedMs(cancel.start) >= cancel.afterMs;
}

}

int main(int argc, char** argv) {
    if (argc < 5) return std::fprintf(stderr, "usage: see the top of subject_mask_probe.cpp\n"), 2;
    Cancel cancel;
    int repeat = 1;
    if (argc >= 7 && std::strncmp(argv[argc - 2], "--", 2) == 0) {
        if (std::strcmp(argv[argc - 2], "--cancel-ms") == 0) cancel.afterMs = std::atol(argv[argc - 1]);
        else repeat = std::atoi(argv[argc - 1]);
        argc -= 2;
    }
    std::ifstream ppm(argv[3], std::ios::binary);
    std::string magic;
    uint32_t width = 0, height = 0, maximum = 0;
    ppm >> magic >> width >> height >> maximum;
    ppm.get();
    std::vector<uint8_t> pixels(size_t(width) * height * 3);
    if (magic != "P6" || maximum != 255 || !ppm.read(reinterpret_cast<char*>(pixels.data()), std::streamsize(pixels.size())))
        return std::fprintf(stderr, "cannot read %s\n", argv[3]), 2;

    sony2fuji_subject_mask_request_v1 request{};
    request.version = SONY2FUJI_SUBJECT_MASK_REQUEST_VERSION;
    request.struct_size = sizeof(request);
    request.pixels = pixels.data();
    request.width = width;
    request.height = height;
    request.row_bytes = size_t(width) * 3;
    request.pixel_format = SONY2FUJI_PIXEL_RGB8;
    request.level = static_cast<sony2fuji_subject_level>(std::atoi(argv[2]));
    if (argc >= 9) {
        request.has_box = 1;
        for (int i = 0; i < 4; ++i) request.box[i] = std::strtof(argv[5 + i], nullptr);
    }
    std::string directories[SONY2FUJI_SUBJECT_LEVEL_COUNT];
    for (int i = 0; i < SONY2FUJI_SUBJECT_LEVEL_COUNT; ++i) {
        directories[i] = std::string(argv[1]) + "/" + sony2fuji_subject_mask_catalog_key(static_cast<sony2fuji_subject_level>(i));
        request.model_directories[i] = directories[i].c_str();
    }
    request.is_cancelled = isCancelled;
    request.cancel_context = &cancel;

    const auto checkStart = Clock::now();
    const int available = sony2fuji_subject_mask_available();
    const long checkMs = elapsedMs(checkStart);
    const long before = meminfoMb("MemAvailable:");
    std::atomic<long> lowest{before};
    std::atomic<bool> done{false};
    std::thread watcher([&] {
        while (!done) {
            lowest = std::min(lowest.load(), meminfoMb("MemAvailable:"));
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    });
    sony2fuji_subject_mask_result_v1 result{};
    for (int i = 1; i < repeat; ++i) {
        const auto start = Clock::now();
        sony2fuji_subject_mask_detect(&request, &result);
        sony2fuji_subject_mask_release(&result);
        const long ms = elapsedMs(start);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::printf("run %d ms=%ld left_mb=%ld\n", i, ms, before - meminfoMb("MemAvailable:"));
    }
    cancel.start = Clock::now();
    const auto status = sony2fuji_subject_mask_detect(&request, &result);
    const long ms = elapsedMs(cancel.start);
    done = true;
    watcher.join();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    std::printf("status=%d outcome=%d level=%d size=%ux%u chars=%zu source=%s ms=%ld check_ms=%ld available=%d peak_mb=%ld left_mb=%ld message=%.300s\n",
                status, result.outcome, result.level, result.width, result.height, result.data ? std::strlen(result.data) : 0u,
                result.source ? result.source : "-", ms, checkMs, available, before - lowest,
                before - meminfoMb("MemAvailable:"), result.message ? result.message : "-");
    int code = status == SONY2FUJI_STATUS_OK ? 0 : 1;
    if (result.outcome == SONY2FUJI_SUBJECT_OK) {
        std::vector<uint8_t> mask(size_t(result.width) * result.height);
        if (sony2fuji_raster_mask_decode(result.data, result.width, result.height, mask.data(), mask.size()) != 0) code = 1;
        std::ofstream out(argv[4], std::ios::binary);
        out << "P5\n" << result.width << " " << result.height << "\n255\n";
        out.write(reinterpret_cast<const char*>(mask.data()), std::streamsize(mask.size()));
    }
    sony2fuji_subject_mask_release(&result);
    return code;
}
