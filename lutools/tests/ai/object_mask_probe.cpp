// 真机检查“选择物体”：像客户端一样调用正式的 C 接口，量时间、内存和取消要等多久，蒙版写成 PGM。
// 用法：object_mask_probe <模型目录> <清单> <输出目录> [键=值 ...]
//   清单一行一条：image <照片.ppm>（相对清单所在目录），后面跟这张照片的 prompt <编号> <有没有框> x0 y0 x1 y1 <点数> [x y 加]...
//   device=显卡  fine=512|768|1024（最多用到哪一档）  fine512=目录 fine768=目录 fine1024=目录
//   cancel=毫秒,毫秒...  只用第一张照片和第一条提示，看过这么久再取消，量还要等多久才返回，
//                        以及接着问两条新提示各要多久（after 可能要重新装模型，next 不用）
#include "sony2fuji/ffi/sony2fuji_object_mask.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
double since(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

// Mac 是本进程占用，Linux 和安卓是整机可用内存（取负数，变大就是用得多）；Windows 在外面用 nvidia-smi 量。
long usedMb() {
#if defined(__APPLE__)
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) return 0;
    return static_cast<long>(info.phys_footprint >> 20);
#else
    std::ifstream file("/proc/meminfo");
    std::string name, rest;
    for (long value = 0; file >> name >> value;) {
        if (name == "MemAvailable:") return -value / 1024;
        std::getline(file, rest);
    }
    return 0;
#endif
}

struct Memory {
    const long before = usedMb();
    std::atomic<long> peak{before};
    std::atomic<bool> done{false};
    std::thread watcher{[this] {
        while (!done) {
            peak = std::max(peak.load(), usedMb());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }};
    ~Memory() { done = true; watcher.join(); }
    void report(const char* what) {
        const long now = usedMb();
        std::printf("memory %s now=%ld peak=%ld\n", what, now - before, peak.load() - before);
        peak = now;
    }
};

struct Cancel {
    double afterMs = -1.0;
    Clock::time_point start = Clock::now();
    double waited() const { return since(start) - afterMs; }
};
int32_t isCancelled(void* context) {
    const auto& cancel = *static_cast<const Cancel*>(context);
    return cancel.afterMs >= 0.0 && since(cancel.start) >= cancel.afterMs;
}

struct Picture {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> pixels;
    explicit Picture(const fs::path& path) {
        std::ifstream file(path, std::ios::binary);
        std::string magic;
        uint32_t maximum = 0;
        file >> magic >> width >> height >> maximum;
        file.get();
        pixels.resize(size_t(width) * height * 3);
        if (magic != "P6" || maximum != 255 || !file.read(reinterpret_cast<char*>(pixels.data()), std::streamsize(pixels.size())))
            throw std::runtime_error("cannot read " + path.string());
    }
};

struct Prompt {
    std::string id;
    int32_t hasBox = 0;
    float box[4]{};
    std::vector<sony2fuji_object_point> points;
};
struct Photo {
    std::string file;
    std::vector<Prompt> prompts;
};

std::vector<Photo> readCases(const fs::path& path) {
    std::vector<Photo> photos;
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);) {
        std::istringstream in(line);
        std::string kind;
        in >> kind;
        if (kind == "image") {
            photos.emplace_back();
            in >> photos.back().file;
        } else if (kind == "prompt" && !photos.empty()) {
            Prompt prompt;
            size_t count = 0;
            in >> prompt.id >> prompt.hasBox;
            for (float& value : prompt.box) in >> value;
            in >> count;
            prompt.points.resize(count);
            for (auto& point : prompt.points) in >> point.x >> point.y >> point.add;
            photos.back().prompts.push_back(std::move(prompt));
        }
    }
    return photos;
}

class Probe {
public:
    Probe(std::string model, std::string out, std::map<std::string, std::string> options)
        : model_(std::move(model)), out_(std::move(out)), options_(std::move(options)) {
        refine_.version = SONY2FUJI_OBJECT_MASK_VERSION;
        refine_.struct_size = sizeof(refine_);
        const char* levels[] = {"512", "768", "1024"};
        for (int i = 0; i < SONY2FUJI_SUBJECT_LEVEL_COUNT; ++i) {
            const auto found = options_.find(std::string("fine") + levels[i]);
            if (found != options_.end()) refine_.fine_model_directories[i] = found->second.c_str();
            if (options_["fine"] == levels[i]) refine_.fine_level = static_cast<sony2fuji_subject_level>(i);
        }
        refine_.free_pixels = refine_.free_chars = 1u << 30;
    }

    sony2fuji_object_session* open(const Picture& picture, Cancel cancel, const std::string& name) {
        sony2fuji_object_open_request_v1 request{};
        request.version = SONY2FUJI_OBJECT_MASK_VERSION;
        request.struct_size = sizeof(request);
        request.pixels = picture.pixels.data();
        request.width = picture.width;
        request.height = picture.height;
        request.row_bytes = size_t(picture.width) * 3;
        request.pixel_format = SONY2FUJI_PIXEL_RGB8;
        request.model_directory = model_.c_str();
        if (!options_["device"].empty()) request.ai_device = options_["device"].c_str();
        request.is_cancelled = isCancelled;
        request.cancel_context = &cancel;
        sony2fuji_object_session* session = nullptr;
        cancel.start = Clock::now();
        const auto status = sony2fuji_object_session_open(&request, &session, &result_);
        report("open", name, status, cancel);
        return session;
    }

    void ask(sony2fuji_object_session* session, const Prompt& prompt, bool refine, Cancel cancel) {
        sony2fuji_object_prompt_v1 request{};
        request.version = SONY2FUJI_OBJECT_MASK_VERSION;
        request.struct_size = sizeof(request);
        request.has_box = prompt.hasBox;
        std::copy(std::begin(prompt.box), std::end(prompt.box), request.box);
        request.points = prompt.points.data();
        request.point_count = static_cast<uint32_t>(prompt.points.size());
        request.is_cancelled = isCancelled;
        request.cancel_context = &cancel;
        cancel.start = Clock::now();
        const auto status = refine ? sony2fuji_object_session_refine(session, &request, &refine_, &result_)
                                   : sony2fuji_object_session_select(session, &request, &result_);
        report(refine ? "refine" : "select", prompt.id, status, cancel);
    }
    bool failed() const { return failed_; }

private:
    void report(const char* what, const std::string& name, sony2fuji_status status, const Cancel& cancel) {
        const double ms = since(cancel.start);
        std::printf("%s %s ms=%.1f status=%d outcome=%d edge=%d size=%ux%u rect=%.6f,%.6f,%.6f,%.6f chars=%zu source=%s message=%.300s\n", what, name.c_str(), ms,
                    status, result_.outcome, result_.edge, result_.width, result_.height, result_.rect[0], result_.rect[1], result_.rect[2], result_.rect[3],
                    result_.data ? std::strlen(result_.data) : 0u, result_.source ? result_.source : "-", result_.message ? result_.message : "-");
        if (cancel.afterMs >= 0.0) std::printf("cancel %s after=%.0f waited=%.1f\n", what, cancel.afterMs, std::max(0.0, cancel.waited()));
        std::fflush(stdout);
        if (status != SONY2FUJI_STATUS_OK || (cancel.afterMs < 0.0 && result_.outcome != SONY2FUJI_SUBJECT_OK)) failed_ = true;
        if (result_.pixels) {
            std::ofstream file(fs::path(out_) / (name + "-" + what + ".pgm"), std::ios::binary);
            file << "P5\n" << result_.width << " " << result_.height << "\n255\n";
            file.write(reinterpret_cast<const char*>(result_.pixels), std::streamsize(size_t(result_.width) * result_.height));
        }
        sony2fuji_object_result_release(&result_);
    }

    std::string model_, out_;
    std::map<std::string, std::string> options_;
    sony2fuji_object_refine_options_v1 refine_{};
    sony2fuji_object_result_v1 result_{};
    bool failed_ = false;
};

// 稍微挪一下，变成没问过的提示；问过的直接用记住的结果，量不出要不要重新装模型。
Prompt moved(Prompt prompt, int times, const char* id) {
    prompt.id = id;
    (prompt.hasBox ? prompt.box[2] : prompt.points.at(0).x) -= 0.005f * static_cast<float>(times);
    return prompt;
}

int run(int argc, char** argv) {
    std::map<std::string, std::string> options;
    for (int i = 4; i < argc; ++i) {
        const std::string text = argv[i];
        options[text.substr(0, text.find('='))] = text.substr(text.find('=') + 1);
    }
    const fs::path cases = argv[2];
    const auto photos = readCases(cases);
    fs::create_directories(argv[3]);
    const auto start = Clock::now();
    const int available = sony2fuji_object_mask_available();
    const char* key = sony2fuji_object_mask_catalog_key();
    std::printf("available=%d ms=%.1f key=%s\n", available, since(start), key ? key : "-");
    if (!available || photos.empty()) return 1;
    std::istringstream times(options["cancel"]);
    Probe probe(argv[1], argv[3], options);
    Memory memory;
    if (times.peek() != std::istringstream::traits_type::eof()) {
        const Picture picture(cases.parent_path() / photos[0].file);
        const Prompt& prompt = photos[0].prompts.at(0);
        sony2fuji_object_session* session = probe.open(picture, {}, photos[0].file);
        int asked = 0;
        for (std::string time; std::getline(times, time, ',');) {
            const Cancel cancel{std::atof(time.c_str())};
            sony2fuji_object_session_close(probe.open(picture, cancel, photos[0].file));
            probe.ask(session, prompt, true, cancel);
            for (const char* id : {"after", "next"}) probe.ask(session, moved(prompt, ++asked, id), false, {});  // 取消过的会话还能用
        }
        probe.ask(session, prompt, true, {});
        sony2fuji_object_session_close(session);
        return probe.failed() ? 1 : 0;
    }
    for (const Photo& photo : photos) {
        if (photo.prompts.empty()) continue;
        const Picture picture(cases.parent_path() / photo.file);
        sony2fuji_object_session* session = probe.open(picture, {}, photo.file);
        memory.report("open");
        if (!session) return 1;
        for (const Prompt& prompt : photo.prompts) {
            probe.ask(session, prompt, false, {});
            memory.report("select");
            probe.ask(session, prompt, true, {});
            memory.report("refine");
        }
        sony2fuji_object_session_idle(session);
        memory.report("idle");
        probe.ask(session, moved(photo.prompts.front(), 1, "resume"), false, {});  // 放掉模型以后再点一次要等多久
        sony2fuji_object_session_close(session);
    }
    return probe.failed() ? 1 : 0;
}

}

int main(int argc, char** argv) {
    if (argc < 4) return std::fprintf(stderr, "usage: see the top of object_mask_probe.cpp\n"), 2;
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        return std::fprintf(stderr, "%s\n", error.what()), 1;
    }
}
