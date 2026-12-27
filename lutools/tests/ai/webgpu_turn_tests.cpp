#include "tests/test_harness.h"

#include "backends/ai/dualdn_runtime.h"
#include "backends/ai/linux/linux_ai_device.h"
#include "backends/ai/object/object_networks.h"
#include "backends/ai/onnx_graph.h"
#include "backends/ai/subject/subject_mask_network.h"
#include "base/gpu_memory_budget.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#define CHECK(condition, message) rawlab::test::check((condition), (message), __FILE__, __LINE__)
#define REQUIRE(condition, message) rawlab::test::require((condition), (message), __FILE__, __LINE__)

// 真的运行库、真的建网络和跑网络的代码，只有显卡是假的：每个模型只有一个自定义节点，建、跑、销毁都由 Card 记下来，
// 同时来了两个就算出错。真显卡上这样会崩溃，所以要在没有显卡的机器上也查得出来。
namespace {

using namespace sony2fuji;
using namespace sony2fuji::ai;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

double since(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

class Card {
public:
    struct Event {
        std::string network, what;
        Clock::time_point begin;
    };

    void reset(std::string provider) {
        std::lock_guard<std::mutex> lock(mutex_);
        provider_ = std::move(provider);
        events_.clear();
        overlaps_ = inside_ = most_ = 0;
        hold_ = {};
    }
    std::string provider() {
        std::lock_guard<std::mutex> lock(mutex_);
        return provider_;
    }
    // 这个网络下一次 what 要占着显卡，直到 release。
    void hold(const std::string& network, const std::string& what) {
        std::lock_guard<std::mutex> lock(mutex_);
        hold_ = network + what;
    }
    void release() {
        { std::lock_guard<std::mutex> lock(mutex_); hold_ = {}; }
        changed_.notify_all();
    }
    void use(const std::string& network, const std::string& what, milliseconds time) {
        std::unique_lock<std::mutex> lock(mutex_);
        events_.push_back({network, what, Clock::now()});
        if (++inside_ > 1) ++overlaps_;
        most_ = std::max(most_, inside_);
        changed_.notify_all();
        changed_.wait_for(lock, time, [] { return false; });
        changed_.wait(lock, [&] { return hold_ != network + what; });
        --inside_;
    }
    // 等到这件事发生了 count 次。
    bool waitFor(const std::string& network, const std::string& what, int count = 1) {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(20), [&] { return countLocked(network, what) >= count; });
    }
    int count(const std::string& network, const std::string& what) {
        std::lock_guard<std::mutex> lock(mutex_);
        return countLocked(network, what);
    }
    std::vector<Event> events() {
        std::lock_guard<std::mutex> lock(mutex_);
        return events_;
    }
    int overlaps() {
        std::lock_guard<std::mutex> lock(mutex_);
        return overlaps_;
    }
    int mostAtOnce() {
        std::lock_guard<std::mutex> lock(mutex_);
        return most_;
    }

private:
    int countLocked(const std::string& network, const std::string& what) const {
        return static_cast<int>(std::count_if(events_.begin(), events_.end(), [&](const Event& event) { return event.network == network && event.what == what; }));
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    std::string provider_, hold_;
    std::vector<Event> events_;
    int inside_ = 0, overlaps_ = 0, most_ = 0;
};

Card& card() {
    static Card& value = *new Card;
    return value;
}

using Shape = std::vector<int64_t>;
struct Port {
    std::string name;
    Shape shape;
};

struct Node {
    std::string network;
    std::vector<Shape> outputs;

    Node(const std::string& name, const std::vector<Port>& ports) : network(name) {
        for (const Port& port : ports) outputs.push_back(port.shape);
        card().use(network, "create", milliseconds(3));
    }
    ~Node() { card().use(network, "destroy", milliseconds(3)); }
    void Compute(OrtKernelContext* raw) {
        const Ort::KernelContext context(raw);
        for (size_t i = 0; i < outputs.size(); ++i) {
            auto output = context.GetOutput(i, outputs[i]);
            std::fill_n(output.GetTensorMutableData<float>(), output.GetTensorTypeAndShapeInfo().GetElementCount(), 0.25f);
        }
        card().use(network, "run", milliseconds(8));
    }
};

struct NodeType : Ort::CustomOpBase<NodeType, Node> {
    std::string name;
    std::vector<Port> inputs, outputs;

    NodeType(std::string type, std::vector<Port> in, std::vector<Port> out)
        : name(std::move(type)), inputs(std::move(in)), outputs(std::move(out)) {}
    void* CreateKernel(const OrtApi&, const OrtKernelInfo*) const { return new Node(name, outputs); }
    const char* GetName() const { return name.c_str(); }
    size_t GetInputTypeCount() const { return inputs.size(); }
    size_t GetOutputTypeCount() const { return outputs.size(); }
    ONNXTensorElementDataType GetInputType(size_t) const { return ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT; }
    ONNXTensorElementDataType GetOutputType(size_t) const { return ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT; }
};

constexpr const char* kDomain = "rawlab.test";
constexpr int kTile = 32, kHalo = 8, kSubject = 64;

const std::vector<std::unique_ptr<NodeType>>& nodeTypes() {
    static const auto& types = *[] {
        auto* all = new std::vector<std::unique_ptr<NodeType>>;
        const std::vector<Port> features{{"image_embed", {1, 256, 64, 64}}, {"high_res_0", {1, 32, 256, 256}}, {"high_res_1", {1, 64, 128, 128}}};
        std::vector<Port> question = features;
        question.insert(question.end(), {{"points", {1, object::kPromptSlots, 2}}, {"labels", {1, object::kPromptSlots}},
                                         {"mask", {1, 1, object::kLogitSize, object::kLogitSize}}, {"has_mask", {1}}});
        const Shape packed{1, 4, kTile, kTile};
        all->push_back(std::make_unique<NodeType>("Denoise", std::vector<Port>{{"packed_raw", packed}, {"k", {1}}, {"b", {1}}}, std::vector<Port>{{"denoised_packed", packed}}));
        all->push_back(std::make_unique<NodeType>("Subject", std::vector<Port>{{"image", {1, 3, kSubject, kSubject}}}, std::vector<Port>{{"mask", {1, 1, kSubject, kSubject}}}));
        all->push_back(std::make_unique<NodeType>("Edge", std::vector<Port>{{"image", {1, 3, kSubject, kSubject}}}, std::vector<Port>{{"mask", {1, 1, kSubject, kSubject}}}));
        all->push_back(std::make_unique<NodeType>("Wrong", std::vector<Port>{{"image", {1, 3, kSubject, kSubject}}}, std::vector<Port>{{"other", {1, 1, kSubject, kSubject}}}));
        all->push_back(std::make_unique<NodeType>("Encoder", std::vector<Port>{{"image", {1, 3, object::kNetworkSize, object::kNetworkSize}}}, features));
        all->push_back(std::make_unique<NodeType>("Decoder", question, std::vector<Port>{
            {"masks", {1, object::kCandidates, object::kLogitSize, object::kLogitSize}}, {"quality", {1, object::kCandidates}}}));
        return all;
    }();
    return types;
}

// 够用的 protobuf：字段号加长度或整数。
std::string number(uint64_t value) {
    std::string bytes;
    for (; value >= 128u; value >>= 7) bytes.push_back(static_cast<char>((value & 127u) | 128u));
    bytes.push_back(static_cast<char>(value));
    return bytes;
}
std::string field(int id, uint64_t value) { return number(static_cast<uint64_t>(id) << 3) + number(value); }
std::string field(int id, const std::string& bytes) { return number((static_cast<uint64_t>(id) << 3) | 2u) + number(bytes.size()) + bytes; }

std::string valueInfo(const Port& port) {
    std::string shape;
    for (const int64_t side : port.shape) shape += field(1, field(1, static_cast<uint64_t>(side)));
    return field(1, port.name) + field(2, field(1, field(1, uint64_t{1}) + field(2, shape)));
}
std::string modelBytes(const NodeType& type) {
    std::string node, values;
    for (const Port& port : type.inputs) { node += field(1, port.name); values += field(11, valueInfo(port)); }
    for (const Port& port : type.outputs) { node += field(2, port.name); values += field(12, valueInfo(port)); }
    const std::string graph = field(1, node + field(4, type.name) + field(7, std::string(kDomain))) + field(2, std::string("test")) + values;
    return field(1, uint64_t{8}) + field(7, graph) + field(8, field(1, std::string()) + field(2, uint64_t{13})) +
           field(8, field(1, std::string(kDomain)) + field(2, uint64_t{1}));
}

struct Models {
    // 同时跑几份时，先跑完的会删掉自己的文件夹，所以不能同名。
    std::filesystem::path root = std::filesystem::temp_directory_path() / ("rawlab-webgpu-turn-" + std::to_string(::getpid()));
    Models() {
        std::filesystem::create_directories(root);
        for (const auto& type : nodeTypes()) std::ofstream(root / (type->name + ".onnx"), std::ios::binary) << modelBytes(*type);
    }
    ~Models() {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
    std::string path(const char* name) const { return (root / (std::string(name) + ".onnx")).u8string(); }
};

const std::function<bool()> kNever = [] { return false; };

struct Jobs {
    Models models;

    // 第一个会话替整个进程登记节点所在的域，运行库在这一步不许两个会话一起来；真的提供者没有自定义的域。
    Jobs() { (void)graph(); }

    // 128×128 的 RAW 打包后每边 64，每块留下 16，一共 16 块。
    RAWBayerOverride denoise(const Progress& progress) const {
        RAWBayerSource source;
        source.width = source.height = 128;
        source.pixels.assign(128u * 128u, 500);
        source.pattern = {0, 1, 3, 2};
        source.white = 1000.0f;
        ModelPackage package;
        package.tileSize = package.rawTileSize = kTile;
        package.rawHalo = kHalo;
        package.paths[0] = models.path("Denoise");
        NoiseParameters noise;
        noise.k = 0.01f;
        RuntimeReport report;
        return denoiseRaw(source, package, noise, Backend::LinuxGpu, report, progress);
    }
    SubjectRun subject(const std::function<bool()>& stop = kNever) const {
        return runSubjectNetwork(models.path("Subject"), kSubject, {}, [](float* input) { std::fill_n(input, 3 * kSubject * kSubject, 0.5f); }, stop);
    }
    ObjectRun encode(const ObjectNetworks& networks, ObjectFeatures& features, const std::function<bool()>& stop = kNever) const {
        return networks.encode(models.path("Encoder"), false, [](float* input) { std::fill_n(input, 3 * object::kNetworkSize * object::kNetworkSize, 0.5f); }, stop, features);
    }
    ObjectRun decode(const ObjectNetworks& networks, const ObjectFeatures& features, const std::function<bool()>& stop = kNever) const {
        ObjectAnswer answer;
        return networks.decode(models.path("Decoder"), features, object::Question{}, stop, answer);
    }
    // “选择物体”修边缘的网络，用完留着。
    SubjectRun edge(const ObjectNetworks& networks, const std::function<bool()>& stop = kNever) const {
        return networks.runFineModel(models.path("Edge"), kSubject, [](float* input) { std::fill_n(input, 3 * kSubject * kSubject, 0.5f); }, stop);
    }
    OnnxGraph graph() const { return OnnxGraph(models.path("Subject"), GraphKind::SubjectMask, kSubject, Backend::LinuxGpu); }
};

bool balanced(const std::string& network) { return card().count(network, "create") == card().count(network, "destroy"); }

// 降噪、选择主体、选择物体各做各的，建、跑、销毁一次也不能撞上。
void testNothingOverlaps(const Jobs& jobs) {
    card().reset("WebGPU");
    std::atomic<bool> done{false};
    std::atomic<int> failures{0};
    std::thread subject([&] { while (!done) if (jobs.subject().status != SubjectRunStatus::Ok) ++failures; });
    std::thread object([&] {
        while (!done) {
            const ObjectNetworks networks = objectNetworks({});
            ObjectFeatures features;
            if (jobs.encode(networks, features).status != SubjectRunStatus::Ok || jobs.decode(networks, features).status != SubjectRunStatus::Ok ||
                jobs.decode(networks, features).status != SubjectRunStatus::Ok) ++failures;
        }
    });
    // 找显卡时试跑的小网络也用同一个上下文；关掉工具时在别的线程上放掉网络。
    std::thread closing([&] {
        while (!done) {
            try {
                (void)jobs.graph();
            } catch (const std::exception&) {
                ++failures;
            }
        }
    });
    for (int i = 0; i < 3; ++i) {
        try {
            const auto result = jobs.denoise([](size_t, size_t) { return true; });
            if (std::any_of(result.normalizedMosaic.begin(), result.normalizedMosaic.end(), [](float value) { return value != 0.25f; })) ++failures;
        } catch (const std::exception&) {
            ++failures;
        }
    }
    done = true;
    for (std::thread* thread : {&subject, &object, &closing}) thread->join();
    CHECK(card().overlaps() == 0, "Two networks used the shared WebGPU context at the same time");
    CHECK(failures == 0, "A job failed or gave a wrong result beside the others");
    CHECK(card().count("Denoise", "run") == 48 && card().count("Subject", "run") > 0 && card().count("Decoder", "run") > 1, "A job never ran");
    CHECK(balanced("Denoise") && balanced("Subject") && balanced("Encoder") && balanced("Decoder"), "A network was never destroyed");
}

// 留着的网络：用的时候排队，被要显存、空闲、关掉工具、叫停的时候也一次都不能撞上。
void testKeptNetworkTakesTurns(const Jobs& jobs) {
    card().reset("WebGPU");
    std::atomic<bool> done{false};
    std::atomic<int> failures{0}, freed{0}, stopped{0};
    std::thread tool([&] {
        for (int round = 0; !done; ++round) {
            const ObjectNetworks networks = objectNetworks({});
            for (int i = 0; i < 6; ++i) {
                const auto end = Clock::now() + milliseconds((round * 7 + i * 5) % 40);
                const bool stops = i % 3 == 1;
                const SubjectRun run = jobs.edge(networks, [&] { return stops && Clock::now() >= end; });
                if (run.status == SubjectRunStatus::Stopped && stops) ++stopped;
                else if (run.status != SubjectRunStatus::Ok || run.mask[0] != 0.25f) ++failures;
                if (i == 3) networks.releaseFineModel();
                if (i == 5 || i == 2) freed += std::async(std::launch::async, [] { return requestGpuMemoryYield(); }).get();
            }
        }
    });
    std::thread asking([&] {  // 多半赶上它正在装或者正在跑
        while (!done) {
            freed += requestGpuMemoryYield();
            std::this_thread::sleep_for(milliseconds(90));
        }
    });
    std::thread subject([&] { while (!done) if (jobs.subject().status != SubjectRunStatus::Ok) ++failures; });
    for (int i = 0; i < 3; ++i) (void)jobs.denoise([](size_t, size_t) { return true; });
    done = true;
    for (std::thread* thread : {&tool, &asking, &subject}) thread->join();
    CHECK(card().overlaps() == 0, "The kept network used the shared WebGPU context beside another one");
    CHECK(failures == 0, "A job failed or gave a wrong result beside the kept network");
    CHECK(card().count("Edge", "run") > 0 && freed > 0 && stopped > 0, "The kept network was never used, given back or stopped");
    std::cout << "The edge network ran " << card().count("Edge", "run") << " times, was given back " << freed << " and stopped " << stopped << " times\n";
    CHECK(balanced("Edge"), "A kept network was never destroyed");
}

// 来要显存的不等显卡，网络在别人用完之后才销毁。叫停过的网络接着用，不再装；也不再问以前那一次要不要停。
void testKeptNetworkIsStoppedAndGivenBack(const Jobs& jobs) {
    card().reset("WebGPU");
    const ObjectNetworks networks = objectNetworks({});
    std::atomic<int> askedFirst{0};
    CHECK(jobs.edge(networks, [&] { ++askedFirst; return false; }).status == SubjectRunStatus::Ok, "The edge network failed");
    const int askedBefore = askedFirst;

    card().hold("Edge", "run");
    std::atomic<bool> stop{false};
    auto running = std::async(std::launch::async, [&] { return jobs.edge(networks, [&] { return stop.load(); }); });
    REQUIRE(card().waitFor("Edge", "run", 2), "The edge network did not run again");
    stop = true;
    std::this_thread::sleep_for(milliseconds(150));  // 这时已经叫停了
    card().release();
    CHECK(running.get().status == SubjectRunStatus::Stopped, "A stopped run gave a result");
    CHECK(jobs.edge(networks).status == SubjectRunStatus::Ok && card().count("Edge", "create") == 1, "A stopped network was not used again");

    card().hold("Subject", "run");
    auto holder = std::async(std::launch::async, [&] { return jobs.subject(); });
    REQUIRE(card().waitFor("Subject", "run"), "The selection did not start");
    const auto waiting = Clock::now();
    CHECK(jobs.edge(networks, [&] { return since(waiting) > 100; }).status == SubjectRunStatus::Stopped, "A waiting run did not stop");
    CHECK(askedFirst == askedBefore, "The kept network still asks the call that loaded it");
    auto asking = std::async(std::launch::async, [] { return requestGpuMemoryYield(); });
    const bool atOnce = asking.wait_for(milliseconds(500)) == std::future_status::ready;
    CHECK(atOnce, "Asking for memory waited for the running network");
    CHECK(card().count("Edge", "destroy") == 0, "The kept network was destroyed while another one was running");
    card().release();
    CHECK(asking.get() && holder.get().status == SubjectRunStatus::Ok, "The kept network was not given back");
    CHECK(jobs.edge(networks).status == SubjectRunStatus::Ok && card().count("Edge", "create") == 2 && card().count("Edge", "destroy") == 1,
          "The network was not gone before it was loaded again");
    CHECK(card().overlaps() == 0, "Giving the network back let two networks use the context at the same time");
}

// 每一步最多让前面的一块先走，不用等整张降完。
void testSelectionGoesBetweenTiles(const Jobs& jobs) {
    card().reset("WebGPU");
    auto denoise = std::async(std::launch::async, [&] { return jobs.denoise([](size_t, size_t) { return true; }); });
    REQUIRE(card().waitFor("Denoise", "run", 2), "The denoise did not start");
    const int before = card().count("Denoise", "run");
    CHECK(jobs.subject().status == SubjectRunStatus::Ok, "The selection failed beside a denoise");
    const int after = card().count("Denoise", "run");
    (void)denoise.get();
    CHECK(after < 16 && after - before <= 5, "A selection waited for more than one tile per step");
}

// 等着显卡的时候取消，不等占着的那一个跑完。
void testCancelWhileWaiting(const Jobs& jobs) {
    const auto returnsQuickly = [&](const char* what, const std::function<bool(const std::function<bool()>& stop)>& stoppedJob) {
        std::atomic<bool> stop{false};
        auto job = std::async(std::launch::async, [&] { return stoppedJob([&stop] { return stop.load(); }); });
        const bool finishedAlone = job.wait_for(milliseconds(150)) == std::future_status::ready;
        const auto asked = Clock::now();
        stop = true;
        const bool returned = job.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
        const double waited = since(asked);
        CHECK(!finishedAlone, std::string(what) + " did not wait for its turn");
        CHECK(returned && waited < 400, std::string(what) + " did not notice that it was cancelled while waiting");
        if (!returned) card().release();
        CHECK(job.get(), std::string(what) + " did not say that it was cancelled");
        std::cout << what << " returned " << waited << " ms after cancel\n";
    };
    const auto cancelledDenoise = [&](const std::function<bool()>& stop) {
        try {
            const auto thread = std::this_thread::get_id();
            (void)jobs.denoise([&](size_t, size_t) {
                CHECK(std::this_thread::get_id() == thread, "The progress callback was called on another thread");
                return !stop();
            });
            return false;
        } catch (const Cancelled&) {
            return true;
        }
    };

    card().reset("WebGPU");
    auto graph = jobs.graph();
    std::fill_n(graph.inputSlotData(0, 0), 3 * kSubject * kSubject, 0.5f);
    card().hold("Subject", "run");
    auto holder = std::async(std::launch::async, [&] { return jobs.subject(); });
    REQUIRE(card().waitFor("Subject", "run"), "The selection did not start");
    returnsQuickly("A terminated network", [&](const std::function<bool()>& stop) {
        std::thread watch([&] {
            while (!stop()) std::this_thread::sleep_for(milliseconds(5));
            graph.terminate();
        });
        bool stopped = false;
        try {
            (void)graph.runSlot(0);
        } catch (const std::exception&) {
            stopped = true;
        }
        watch.join();
        return stopped;
    });
    returnsQuickly("Select Subject", [&](const std::function<bool()>& stop) { return jobs.subject(stop).status == SubjectRunStatus::Stopped; });
    returnsQuickly("The object encoder", [&](const std::function<bool()>& stop) {
        ObjectFeatures features;
        return jobs.encode(objectNetworks({}), features, stop).status == SubjectRunStatus::Stopped;
    });
    returnsQuickly("An edge network that is not loaded", [&](const std::function<bool()>& stop) { return jobs.edge(objectNetworks({}), stop).status == SubjectRunStatus::Stopped; });
    returnsQuickly("A denoise that has not begun", cancelledDenoise);
    card().release();
    CHECK(holder.get().status == SubjectRunStatus::Ok, "The job that had the card was disturbed");

    // 降噪做到一半，下一块等着显卡：网络在另一个线程上等，取消要从任务线程传过去，留下的网络之后再销毁。
    card().reset("WebGPU");
    const ObjectNetworks networks = objectNetworks({});
    ObjectFeatures features;
    REQUIRE(jobs.encode(networks, features).status == SubjectRunStatus::Ok, "The encoder failed");
    card().hold("Subject", "run");
    std::future<SubjectRun> second;
    returnsQuickly("A denoise in the middle", [&](const std::function<bool()>& stop) {
        std::atomic<bool> begun{false};
        second = std::async(std::launch::async, [&] {
            while (!begun) std::this_thread::yield();
            return jobs.subject();
        });
        return cancelledDenoise([&] {
            if (card().count("Denoise", "run") > 0) begun = true;
            return stop();
        });
    });
    CHECK(card().count("Denoise", "destroy") == 0, "A network was destroyed while another one was running");
    card().release();
    CHECK(second.get().status == SubjectRunStatus::Ok, "The job that had the card was disturbed");
    CHECK(jobs.subject().status == SubjectRunStatus::Ok && balanced("Denoise"), "The network of a cancelled denoise stayed");
    CHECK(card().overlaps() == 0, "Cancelling let two networks use the context at the same time");
}

// 关闭工具时放掉网络，不等别人跑完；真正销毁在别人用完之后，又在下一个网络建好之前。
void testDestroyDoesNotWait(const Jobs& jobs) {
    card().reset("WebGPU");
    const ObjectNetworks networks = objectNetworks({});
    ObjectFeatures features;
    REQUIRE(jobs.encode(networks, features).status == SubjectRunStatus::Ok && jobs.decode(networks, features).status == SubjectRunStatus::Ok, "The object networks failed");
    card().hold("Subject", "run");
    auto holder = std::async(std::launch::async, [&] { return jobs.subject(); });
    REQUIRE(card().waitFor("Subject", "run"), "The selection did not start");
    auto closing = std::async(std::launch::async, networks.release);
    CHECK(closing.wait_for(milliseconds(500)) == std::future_status::ready, "Closing waited for the running network");
    CHECK(card().count("Decoder", "destroy") == 0, "A network was destroyed while another one was running");
    auto next = std::async(std::launch::async, [&] { return jobs.decode(networks, features); });
    card().release();
    closing.get();
    CHECK(holder.get().status == SubjectRunStatus::Ok && next.get().status == SubjectRunStatus::Ok, "A job failed after closing");
    std::vector<std::string> decoder;
    for (const auto& event : card().events()) if (event.network == "Decoder") decoder.push_back(event.what);
    CHECK(decoder == (std::vector<std::string>{"create", "run", "destroy", "create", "run"}), "The old network was not gone before the new one came");
    CHECK(card().overlaps() == 0, "Closing let two networks use the context at the same time");
}

// 叫停的、出错的都要把位置让出来，否则后面的永远等不到。
void testTurnIsGivenBack(const Jobs& jobs) {
    card().reset("WebGPU");
    card().hold("Subject", "run");
    auto holder = std::async(std::launch::async, [&] { return jobs.subject(); });
    REQUIRE(card().waitFor("Subject", "run"), "The selection did not start");
    std::atomic<bool> asked{false};
    bool threw = false;
    try {
        (void)jobs.subject([&]() -> bool { asked = true; throw std::runtime_error("callback"); });
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(asked || threw, "A waiting job never asked whether to stop");
    card().release();
    (void)holder.get();

    bool rejected = false;
    try {
        OnnxGraph wrong(jobs.models.path("Wrong"), GraphKind::SubjectMask, kSubject, Backend::LinuxGpu);
    } catch (const ModelContractError&) {
        rejected = true;
    }
    CHECK(rejected && balanced("Wrong"), "A model that does not fit was kept");
    CHECK(jobs.subject().status == SubjectRunStatus::Ok && card().overlaps() == 0, "The next job never got its turn");
}

// 先来先走，谁也不会一直被后来的插队。
void testFirstComeFirstServed(const Jobs& jobs) {
    card().reset("WebGPU");
    card().hold("Subject", "run");
    auto holder = std::async(std::launch::async, [&] { return jobs.subject(); });
    REQUIRE(card().waitFor("Subject", "run"), "The selection did not start");
    const ObjectNetworks networks = objectNetworks({});
    ObjectFeatures features;
    std::array<std::atomic<int>, 3> asked{};
    // 问过几次要不要停，说明已经排上了，再让下一个来。
    const auto queued = [&](size_t i) { for (int tries = 0; tries < 100 && asked[i] < 5; ++tries) std::this_thread::sleep_for(milliseconds(5)); };
    auto encoder = std::async(std::launch::async, [&] { return jobs.encode(networks, features, [&] { ++asked[0]; return false; }); });
    queued(0);
    auto denoise = std::async(std::launch::async, [&] { return jobs.denoise([&](size_t, size_t) { ++asked[1]; return true; }); });
    queued(1);
    auto subject = std::async(std::launch::async, [&] { return jobs.subject([&] { ++asked[2]; return false; }); });
    queued(2);
    card().release();
    CHECK(holder.get().status == SubjectRunStatus::Ok && encoder.get().status == SubjectRunStatus::Ok && subject.get().status == SubjectRunStatus::Ok, "A waiting job failed");
    (void)denoise.get();
    std::vector<std::string> created;
    for (const auto& event : card().events()) if (event.what == "create") created.push_back(event.network);
    CHECK(created == (std::vector<std::string>{"Subject", "Encoder", "Denoise", "Subject"}), "A later job went first");
}

// 别的后端每个会话各有一份，照旧同时跑。
void testOtherProvidersRunTogether(const Jobs& jobs) {
    card().reset("CUDA");
    card().hold("Subject", "run");
    auto first = std::async(std::launch::async, [&] { return jobs.subject(); });
    REQUIRE(card().waitFor("Subject", "run"), "The first job did not start");
    auto second = std::async(std::launch::async, [&] { return jobs.subject(); });
    CHECK(card().waitFor("Subject", "run", 2) && card().mostAtOnce() == 2, "A provider without a shared context waited");
    card().release();
    CHECK(first.get().status == SubjectRunStatus::Ok && second.get().status == SubjectRunStatus::Ok, "A job failed");
}

}

// 换掉 linux_ai_device.cpp：这台机器有一块用 provider() 的显卡，会话里多了上面那些节点，由处理器来算。
namespace sony2fuji::ai {
std::vector<DirectMLAdapter> enumerateLinuxAiAdapters(bool) { return {findLinuxAiAdapter({}, false)}; }
DirectMLAdapter findLinuxAiAdapter(const std::string&, bool) {
    DirectMLAdapter adapter;
    adapter.id = "test";
    adapter.provider = card().provider();
    adapter.available = true;
    return adapter;
}
bool linuxAiHardwareAvailable(bool) { return true; }
std::string linuxAiDevicesJSON(bool) { return {}; }
std::string linuxAiRuntimeVersion(const DirectMLAdapter*) { return "test"; }
void appendLinuxAiExecutionProvider(Ort::Env&, Ort::SessionOptions& options, const DirectMLAdapter&, AIDiagnostics*, bool) {
    static const Ort::CustomOpDomain& domain = *[] {
        auto* value = new Ort::CustomOpDomain(kDomain);
        for (const auto& type : nodeTypes()) value->Add(type.get());
        return value;
    }();
    options.Add(domain);
}
}

int main() {
    try {
        const Jobs jobs;
        testNothingOverlaps(jobs);
        testKeptNetworkTakesTurns(jobs);
        testKeptNetworkIsStoppedAndGivenBack(jobs);
        testSelectionGoesBetweenTiles(jobs);
        testCancelWhileWaiting(jobs);
        testDestroyDoesNotWait(jobs);
        testTurnIsGivenBack(jobs);
        testFirstComeFirstServed(jobs);
        testOtherProvidersRunTogether(jobs);
    } catch (const std::exception& error) {
        std::cerr << "webgpu_turn_tests aborted: " << error.what() << '\n';
        return 1;
    }
    std::cout << "webgpu_turn_tests: " << rawlab::test::checkCount() << " checks, "
              << rawlab::test::failureCount() << " failures\n";
    return rawlab::test::exitCode();
}
