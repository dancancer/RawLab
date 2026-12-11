#include <libraw/libraw.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
// 与 aahd_parallel.inc 的条带几何、批大小一致；改动几何时需同步。
constexpr int kCoreRows = 256;

enum Scene { Noise, Flat, HotDead, Shadow, Stripes, DenseDefects, SceneCount };

class SyntheticRaw : public LibRaw {
public:
    SyntheticRaw(int width, int height, int colors, Scene scene) {
        imgdata.sizes.width = imgdata.sizes.iwidth = width;
        imgdata.sizes.height = imgdata.sizes.iheight = height;
        imgdata.idata.colors = colors;
        imgdata.idata.filters = colors == 4 ? 0xb4b4b4b4U : 0x94949494U;
        // 非对角相机矩阵让 YUV 三个分量都参与方向判定。
        const float camera[3][4] = {{1.1f, -0.2f, 0.05f, 0}, {-0.1f, 1.0f, 0.1f, 0}, {0.02f, -0.3f, 1.2f, 0}};
        std::memcpy(imgdata.color.rgb_cam, camera, sizeof camera);
        imgdata.image = static_cast<ushort (*)[4]>(std::calloc(size_t(width) * height, sizeof(ushort[4])));
        if (!imgdata.image) throw std::bad_alloc();
        uint32_t seed = 0x7492bafeU + uint32_t(scene) * 0x9e3779b9U;
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            int value = 0;
            switch (scene) {
                case Noise: value = seed & 65535; break;
                case Flat: value = 12000; break;
                // 稀疏热/死像素触发 hide_hots 的替换。
                case HotDead: value = seed % 97 < 3 ? (seed & 1 ? 65000 : 1) : 4000 + int(seed & 1023); break;
                // 暗部含零值：零值像素不进入通道极值与初值复制。
                case Shadow: value = int(seed % 48); break;
                case Stripes: value = ((x / 3 + y / 5) & 1) ? 30000 + int(seed & 255) : 2000 + int(seed & 255); break;
                case DenseDefects: value = seed % 7 == 0 ? 0 : seed % 5 == 0 ? 60000 : int(seed & 63); break;
                case SceneCount: break;
            }
            imgdata.image[size_t(y) * width + x][fcol(y, x)] = ushort(value);
        }
    }
    void interpolate() { aahd_interpolate(); }
    size_t pixels() const { return size_t(imgdata.sizes.width) * imgdata.sizes.height; }
    uint64_t fingerprint() const {
        uint64_t hash = UINT64_C(14695981039346656037);
        for (size_t i = 0; i < pixels(); ++i)
            for (int c = 0; c < imgdata.idata.colors; ++c) {
                hash = (hash ^ (imgdata.image[i][c] & 255)) * UINT64_C(1099511628211);
                hash = (hash ^ (imgdata.image[i][c] >> 8)) * UINT64_C(1099511628211);
            }
        return hash;
    }
    std::vector<ushort> pixelsCopy() const {
        const auto* first = &imgdata.image[0][0];
        return std::vector<ushort>(first, first + pixels() * 4);
    }
};

struct Progress {
    std::vector<std::array<int, 3>> calls;
    int cancelAt = -1;
    static int callback(void* context, LibRaw_progress stage, int iteration, int expected) {
        auto& state = *static_cast<Progress*>(context);
        state.calls.push_back({int(stage), iteration, expected});
        return int(state.calls.size()) == state.cancelAt;
    }
};

struct Shape { int width, height, colors; };

// 覆盖 2x2 最小尺寸、边界、非 256 整数倍高度、残缺末带、多批次（光晕跨批交接）与三/四色。
const std::array<Shape, 12> kShapes{{
    {2, 2, 3}, {3, 5, 3}, {7, 7, 3}, {8, 8, 4}, {17, 259, 3}, {33, 300, 4},
    {64, 513, 3}, {65, 767, 4}, {130, 1025, 3}, {511, 519, 4}, {24, 2310, 3}, {21, 2311, 4}
}};

// LibRaw 0.22.2 单线程 aahd_interpolate 加与补丁相同的 64 位平方和修正后的结果；全部通道，
// 含边界。由 Apple clang arm64 生成。
const std::array<uint64_t, kShapes.size() * SceneCount> kExpected{{
    14991656948294533607ULL, 8653283665852418821ULL, 10810858970780230107ULL,
    15538989459620112211ULL, 6841005722645362849ULL, 1796562229897208896ULL,
    12147620117227077620ULL, 1092379841818557539ULL, 3903383352801021622ULL,
    14250782781418041135ULL, 1399353363293292435ULL, 14146716571660681804ULL,
    318125984659300658ULL, 17799418879796020499ULL, 11186380670622945141ULL,
    3391443583793145681ULL, 15890788804315757411ULL, 1747495000760874958ULL,
    15578434051447143674ULL, 4833391273723454622ULL, 9893377185951654796ULL,
    14779741624986289400ULL, 15912042564818801860ULL, 7489729868390100241ULL,
    17278074623732765978ULL, 10475013988127007299ULL, 10293954614443875621ULL,
    4674576832287260902ULL, 13852401879584358507ULL, 12938339783877170202ULL,
    6028627882524914674ULL, 9734305234633258816ULL, 17816482210942116316ULL,
    8320895894977355695ULL, 7249486262792887582ULL, 7756149218487029334ULL,
    4355872205607135837ULL, 13027395222665135669ULL, 5258217551418971003ULL,
    1988607516436795049ULL, 10378408753898874034ULL, 12627639529347817198ULL,
    11048482865312552721ULL, 11618131731246946955ULL, 17243604933634711258ULL,
    7561438537996232394ULL, 132198115434481653ULL, 15133348845301856326ULL,
    12029807498342359946ULL, 5121479523177776037ULL, 2252661754282201692ULL,
    13002492288558290060ULL, 2099474034198108624ULL, 18235935822548648928ULL,
    632905480797438188ULL, 13581378687869385605ULL, 16654928464070293776ULL,
    8344898053186286495ULL, 6478669530774737250ULL, 2972839523291879980ULL,
    9416595024586770737ULL, 15152809396919788438ULL, 10978766652781560426ULL,
    4623188911973324755ULL, 13715213375103185549ULL, 15200262927146999353ULL,
    8527740943761517073ULL, 17992749887489722635ULL, 7636489098786111482ULL,
    7903874263415633062ULL, 10292826406352798906ULL, 12783556293719399093ULL
}};

int env_workers() {
    const char* raw = std::getenv("OMP_NUM_THREADS");
    const int value = raw ? std::atoi(raw) : 0;
    return value > 0 ? value : 0;
}

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

std::string label(const Shape& shape, int scene) {
    return std::to_string(shape.width) + "x" + std::to_string(shape.height) + "/" +
        std::to_string(shape.colors) + "c scene " + std::to_string(scene);
}

std::vector<std::array<int, 3>> expectedCalls(int height, int workers) {
    const int bands = (height + kCoreRows - 1) / kCoreRows;
    const int batch = 2 * std::max(1, std::min(workers, bands));
    std::vector<std::array<int, 3>> calls;
    for (int first = 0; first < bands; first += batch)
        calls.push_back({int(LIBRAW_PROGRESS_INTERPOLATE), first + 1, bands});
    return calls;
}

// 取消发生在批次边界：已完成批次的核心行等于完整结果，其余行保持输入原样。
void checkCancellation(const Shape& shape, Scene scene, int workers, const std::vector<ushort>& reference) {
    const auto calls = expectedCalls(shape.height, workers);
    for (size_t cancelAt = 1; cancelAt <= calls.size(); ++cancelAt) {
        auto raw = std::make_unique<SyntheticRaw>(shape.width, shape.height, shape.colors, scene);
        const auto input = raw->pixelsCopy();
        Progress progress;
        progress.cancelAt = int(cancelAt);
        raw->set_progress_handler(&Progress::callback, &progress);
        bool cancelled = false;
        try { raw->interpolate(); }
        catch (LibRaw_exceptions error) { cancelled = error == LIBRAW_EXCEPTION_CANCELLED_BY_CALLBACK; }
        require(cancelled, "AAHD cancellation lost: " + label(shape, scene));
        require(progress.calls.size() == cancelAt, "AAHD continued after cancellation: " + label(shape, scene));
        const int doneRows = std::min(shape.height, (calls[cancelAt - 1][1] - 1) * kCoreRows);
        const auto actual = raw->pixelsCopy();
        const auto split = std::ptrdiff_t(doneRows) * shape.width * 4;
        require(std::equal(actual.begin(), actual.begin() + split, reference.begin()),
                "AAHD cancellation lost finished bands: " + label(shape, scene));
        require(std::equal(actual.begin() + split, actual.end(), input.begin() + split),
                "AAHD cancellation touched pending bands: " + label(shape, scene));
    }
    // 取消不留下进程级状态：随后的完整插值仍得到同一结果。
    auto again = std::make_unique<SyntheticRaw>(shape.width, shape.height, shape.colors, scene);
    again->interpolate();
    require(again->pixelsCopy() == reference, "AAHD differs after cancellation: " + label(shape, scene));
}
}

int main(int argc, char**) {
    try {
        const bool print = argc > 1;
        size_t index = 0;
        for (const auto& shape : kShapes) for (int scene = 0; scene < SceneCount; ++scene, ++index) {
            auto raw = std::make_unique<SyntheticRaw>(shape.width, shape.height, shape.colors, Scene(scene));
            raw->interpolate();
            const auto actual = raw->fingerprint();
            if (print) { std::cout << "    " << actual << "ULL,\n"; continue; }
            require(actual == kExpected[index], "released AAHD fingerprint mismatch " + std::to_string(index) +
                    " (" + label(shape, scene) + ")");
        }
        if (print) return 0;

        // 条带几何不随 worker 数变化：同一进程内显式切换并发数，结果逐位相同，回调序列可预期。
        const int defaultWorkers = env_workers();
        for (int workers : {1, 2, 3, 4, 7}) {
            rawlab_libraw_set_max_threads(workers);
            index = 0;
            for (const auto& shape : kShapes) for (int scene = 0; scene < SceneCount; ++scene, ++index) {
                auto raw = std::make_unique<SyntheticRaw>(shape.width, shape.height, shape.colors, Scene(scene));
                Progress progress;
                raw->set_progress_handler(&Progress::callback, &progress);
                raw->interpolate();
                require(raw->fingerprint() == kExpected[index],
                        "AAHD differs with " + std::to_string(workers) + " workers: " + label(shape, scene));
                require(progress.calls == expectedCalls(shape.height, workers),
                        "AAHD callback sequence changed: " + label(shape, scene));
            }
        }

        // CTest 用 OMP_NUM_THREADS 选择单/多 worker；未设置时取 2，保证有多个批次可取消。
        const int cancelWorkers = defaultWorkers > 0 ? defaultWorkers : 2;
        rawlab_libraw_set_max_threads(cancelWorkers);
        for (const auto& shape : kShapes)
            for (Scene scene : {Noise, HotDead}) {
                auto full = std::make_unique<SyntheticRaw>(shape.width, shape.height, shape.colors, scene);
                full->interpolate();
                checkCancellation(shape, scene, cancelWorkers, full->pixelsCopy());
            }
        rawlab_libraw_set_max_threads(0);
        std::cout << "PASS released AAHD pixels across worker counts, boundaries, progress and cancellation\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
