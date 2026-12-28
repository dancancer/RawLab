#include "domain/effects/object/object_edges.h"

#include "base/cpu_executor.h"
#include "domain/effects/raster_mask_codec.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <numeric>
#include <utility>

namespace sony2fuji::object {
namespace {

using subject::Crop;
using subject::MaskPixels;

constexpr double kSpeckCells = 6.0;   // 小于这么多格的碎块和小洞是噪声
constexpr double kCoreShare = 0.80;   // 物体内部至少有这么多也被细蒙版选中
constexpr double kThickCells = 2.5;   // 差别里放得下半径为 min(这么多格, 物体边长的 6%) 的圆，就算粗
constexpr double kThickShare = 0.06;
constexpr int kGrowth = 3;            // 粗的差别连同它的边角一起听粗选区：向外扩这么多倍半径
constexpr double kPointReach = 6.0;   // 用户的点管多远，单位是上面的半径
// 界面按“到没到一半”认一个点在选区里还是外面，所以点说了算的地方至少停在一半的这一边或那一边。
constexpr float kJustSelected = 128.0f / 255.0f, kJustUnselected = 127.0f / 255.0f;
constexpr int kStoredZeros = 2;       // 只存一块时四周留的 0，取样才会在边上淡出
constexpr uint32_t kStoredLongEdges[] = {2048, 1536, 1024, 512};
constexpr size_t kRowGrain = 16;

template <typename T>
struct Plane {
    int width = 0, height = 0;
    std::vector<T> values;

    Plane(int w, int h) : width(w), height(h), values(static_cast<size_t>(w) * h) {}
    T* row(int y) noexcept { return values.data() + static_cast<size_t>(y) * width; }
    const T* row(int y) const noexcept { return values.data() + static_cast<size_t>(y) * width; }
};
using Bits = Plane<uint8_t>;  // 只有 0 和 1

template <typename RowWork>
void eachRow(int height, RowWork work) {
    CpuExecutor::parallelForRanges(static_cast<size_t>(height), kRowGrain, [&](size_t begin, size_t end) {
        for (size_t y = begin; y < end; ++y) work(static_cast<int>(y));
    });
}

// 照片宽高各 256 格，一格相当于多少个像素。
double cellSize(uint32_t width, uint32_t height) noexcept {
    return std::sqrt(static_cast<double>(width) / kLogitSize * height / kLogitSize);
}

struct Pixel {
    int x, y;
};
Pixel pixelAt(const Point& point, uint32_t width, uint32_t height) noexcept {
    return {std::min(static_cast<int>(point.x * width), static_cast<int>(width) - 1),
            std::min(static_cast<int>(point.y * height), static_cast<int>(height) - 1)};
}

struct Run {
    int y, x0, x1, part;  // x1 不含
};
// 把等于 value 的像素分成互不相连的块。
struct Parts {
    std::vector<Run> runs;
    std::vector<int64_t> areas;  // 按块的编号

    Parts(const Bits& image, uint8_t value, bool diagonal) {
        std::vector<int> parent;
        const auto root = [&parent](int part) {
            while (parent[part] != part) part = parent[part] = parent[parent[part]];
            return part;
        };
        const int touch = diagonal ? 1 : 0;
        size_t above = 0, aboveEnd = 0;  // 上一行的几段
        for (int y = 0; y < image.height; ++y) {
            const uint8_t* row = image.row(y);
            const size_t rowBegin = runs.size();
            for (int x = 0; x < image.width;) {
                const void* start = std::memchr(row + x, value, static_cast<size_t>(image.width - x));
                if (!start) break;
                const int x0 = static_cast<int>(static_cast<const uint8_t*>(start) - row);
                const void* end = std::memchr(row + x0, value ^ 1, static_cast<size_t>(image.width - x0));
                x = end ? static_cast<int>(static_cast<const uint8_t*>(end) - row) : image.width;
                int part = -1;
                while (above < aboveEnd && runs[above].x1 + touch <= x0) ++above;
                for (size_t i = above; i < aboveEnd && runs[i].x0 < x + touch; ++i) {
                    const int other = root(runs[i].part);
                    if (part < 0) part = other;
                    parent[other] = part;
                }
                if (part < 0) {
                    part = static_cast<int>(parent.size());
                    parent.push_back(part);
                }
                runs.push_back({y, x0, x, part});
            }
            above = rowBegin;
            aboveEnd = runs.size();
        }
        areas.assign(parent.size(), 0);
        for (Run& run : runs) {
            run.part = root(run.part);
            areas[run.part] += run.x1 - run.x0;
        }
    }

    int partAt(Pixel pixel) const noexcept {
        const auto run = std::find_if(runs.begin(), runs.end(), [pixel](const Run& r) {
            return r.y == pixel.y && r.x0 <= pixel.x && pixel.x < r.x1;
        });
        return run == runs.end() ? -1 : run->part;
    }
};

void fill(Bits& image, const Run& run, uint8_t value) noexcept {
    std::memset(image.row(run.y) + run.x0, value, static_cast<size_t>(run.x1 - run.x0));
}

// 圆盘每一行的半宽，下标是离圆心几行。取整方法与参考实现用的 OpenCV 相同。
std::vector<int> discRows(int radius) {
    std::vector<int> half(static_cast<size_t>(radius) + 1);
    for (int dy = 0; dy <= radius; ++dy) half[dy] = static_cast<int>(std::lround(std::sqrt(static_cast<double>(radius * radius - dy * dy))));
    return half;
}

// 离 value 不超过圆盘的像素为 1，其余为 0。图外不算 value。
Bits within(const Bits& image, uint8_t value, int radius) {
    const std::vector<int> half = discRows(radius);
    Bits distance(image.width, image.height);  // 同一行里最近的 value 有多远，最多记 255；半径远小于它
    std::vector<uint8_t> used(static_cast<size_t>(image.height));
    eachRow(image.height, [&](int y) {
        const uint8_t* row = image.row(y);
        used[y] = std::memchr(row, value, static_cast<size_t>(image.width)) != nullptr;
        if (!used[y]) return;
        uint8_t* out = distance.row(y);
        int gap = 255;
        for (int x = 0; x < image.width; ++x) out[x] = static_cast<uint8_t>(gap = row[x] == value ? 0 : std::min(255, gap + 1));
        gap = 255;
        for (int x = image.width - 1; x >= 0; --x) out[x] = static_cast<uint8_t>(gap = std::min<int>(out[x], gap + 1));
    });
    Bits result(image.width, image.height);
    eachRow(image.height, [&](int y) {
        const int width = image.width;  // 写 uint8_t 可能改到任何东西，不用局部变量编译器就不敢向量化
        uint8_t* out = result.row(y);
        for (int from = std::max(0, y - radius); from <= std::min(image.height - 1, y + radius); ++from) {
            if (!used[from]) continue;
            const uint8_t* row = distance.row(from);
            const uint8_t limit = static_cast<uint8_t>(half[std::abs(from - y)]);
            for (int x = 0; x < width; ++x) out[x] |= static_cast<uint8_t>(row[x] <= limit);
        }
    });
    return result;
}

Bits dilate(const Bits& image, int radius) { return within(image, 1, radius); }

Bits erode(const Bits& image, int radius) {
    Bits result = within(image, 0, radius);
    for (uint8_t& value : result.values) value ^= 1;
    return result;
}

int64_t countOnes(const Bits& image) noexcept {
    return std::accumulate(image.values.begin(), image.values.end(), int64_t{0});
}

// 从 seed 出发，每步走 3 个像素，只走 allowed 里的像素。
void growInside(Bits& seed, const Bits& allowed, int steps) {
    constexpr int kStride = 3;
    const std::vector<int> half = discRows(kStride);
    const auto inside = [&](int x, int y) { return x >= 0 && y >= 0 && x < seed.width && y < seed.height; };
    std::vector<Pixel> frontier, next;
    for (int y = 0; y < seed.height; ++y) {
        const uint8_t* row = seed.row(y);
        for (int x = 0; x < seed.width; ++x) {
            if (!row[x]) continue;
            const bool edge = (inside(x - 1, y) && !row[x - 1]) || (inside(x + 1, y) && !row[x + 1]) ||
                              (inside(x, y - 1) && !seed.row(y - 1)[x]) || (inside(x, y + 1) && !seed.row(y + 1)[x]);
            if (edge) frontier.push_back({x, y});
        }
    }
    for (; steps > 0 && !frontier.empty(); --steps) {
        next.clear();
        for (const Pixel from : frontier) {
            for (int y = std::max(0, from.y - kStride); y <= std::min(seed.height - 1, from.y + kStride); ++y) {
                const int reach = half[std::abs(y - from.y)];
                for (int x = std::max(0, from.x - reach); x <= std::min(seed.width - 1, from.x + reach); ++x) {
                    if (seed.row(y)[x] || !allowed.row(y)[x]) continue;
                    seed.row(y)[x] = 1;
                    next.push_back({x, y});
                }
            }
        }
        frontier.swap(next);
    }
}

int blurRadius(double sigma) noexcept { return (static_cast<int>(std::lround(sigma * 8.0 + 1.0)) | 1) / 2; }

// 高斯柔化，图外按镜像延伸。
Plane<float> blur(const Bits& image, double sigma) {
    const int radius = blurRadius(sigma);
    std::vector<float> weights(static_cast<size_t>(radius) + 1);
    double sum = 0.0;
    for (int i = 0; i <= radius; ++i) sum += (i ? 2.0 : 1.0) * std::exp(-0.5 * i * i / (sigma * sigma));
    for (int i = 0; i <= radius; ++i) weights[i] = static_cast<float>(std::exp(-0.5 * i * i / (sigma * sigma)) / sum);
    const auto mirrored = [](int at, int size) {
        if (size == 1) return 0;
        const int period = 2 * (size - 1);
        at = ((at % period) + period) % period;
        return at < size ? at : period - at;
    };
    std::vector<uint8_t> used(static_cast<size_t>(image.height));
    for (int y = 0; y < image.height; ++y) used[y] = std::memchr(image.row(y), 1, static_cast<size_t>(image.width)) != nullptr;
    Plane<float> result(image.width, image.height);
    eachRow(image.height, [&](int y) {
        const auto first = used.begin() + std::max(0, y - radius), last = used.begin() + std::min(image.height, y + radius + 1);
        if (std::find(first, last, uint8_t{1}) == last) return;
        const int width = image.width;
        std::vector<float> line(static_cast<size_t>(width + 2 * radius));
        float* middle = line.data() + radius;
        for (int i = 0; i <= radius; ++i) {
            const uint8_t* above = image.row(mirrored(y - i, image.height));
            const uint8_t* below = image.row(mirrored(y + i, image.height));
            const float weight = i ? weights[i] : weights[0] * 0.5f;
            for (int x = 0; x < width; ++x) middle[x] += weight * static_cast<float>(above[x] + below[x]);
        }
        for (int i = 1; i <= radius; ++i) {
            middle[-i] = middle[mirrored(-i, width)];
            middle[width - 1 + i] = middle[mirrored(width - 1 + i, width)];
        }
        float* out = result.row(y);
        for (int x = 0; x < width; ++x) out[x] = weights[0] * middle[x];
        for (int i = 1; i <= radius; ++i) {
            const float weight = weights[i];
            for (int x = 0; x < width; ++x) out[x] += weight * (middle[x - i] + middle[x + i]);
        }
    });
    return result;
}

double softness(double cell) noexcept { return std::max(0.7, 0.3 * cell); }

// 柔化会把小碎块和细条拉到一半以下，把小洞和细缝拉到一半以上。点所在的那一块要留在用户要的一边，
// 不然界面会把下一次点认反。只管点附近。
void keepSides(const Bits& inside, const std::vector<Point>& points, double cell, Plane<float>& soft) {
    const int reach = static_cast<int>(std::ceil(kSpeckCells * cell));
    for (const Point& point : points) {
        const Pixel at = pixelAt(point, static_cast<uint32_t>(inside.width), static_cast<uint32_t>(inside.height));
        const uint8_t side = point.add ? 1 : 0;
        const int left = std::max(0, at.x - reach), top = std::max(0, at.y - reach);
        Bits piece(std::min(inside.width, at.x + reach + 1) - left, std::min(inside.height, at.y + reach + 1) - top);
        for (int y = 0; y < piece.height; ++y) std::copy_n(inside.row(top + y) + left, piece.width, piece.row(y));
        const Parts parts(piece, side, false);
        const int part = parts.partAt({at.x - left, at.y - top});  // 模型没听这个点时没有这一块
        for (const Run& run : parts.runs) {
            if (run.part != part) continue;
            float* row = soft.row(top + run.y) + left;
            for (int x = run.x0; x < run.x1; ++x) row[x] = point.add ? std::max(row[x], kJustSelected) : std::min(row[x], kJustUnselected);
        }
    }
}

// 用户框住的是哪一块；没有就是 -1。被“去”点点中的碎块不算；点中的东西已经没了时，框里剩下的碎块都是它的碎屑。
// 框常常画得松，旁边的大物体会伸进来，所以既看它占了框里多少，也看它自己有多少在框里。
int boxedPart(const subject::Box& box, const Bits& image, const Parts& parts, const std::vector<Point>& points, const std::vector<uint8_t>& keep) {
    const double left = box.x0 * image.width, right = box.x1 * image.width, top = box.y0 * image.height, bottom = box.y1 * image.height;
    std::vector<double> scores(parts.areas.size());
    for (const Run& run : parts.runs) {
        const double across = std::min<double>(run.x1, right) - std::max<double>(run.x0, left);
        const double down = std::min(run.y + 1.0, bottom) - std::max<double>(run.y, top);
        if (across > 0.0 && down > 0.0) scores[run.part] += across * down;
    }
    for (size_t part = 0; part < scores.size(); ++part) {
        if (scores[part] > 0.0) scores[part] *= scores[part] / static_cast<double>(parts.areas[part]);
    }
    for (const Point& point : points) {
        if (point.add) continue;
        const int part = parts.partAt(pixelAt(point, static_cast<uint32_t>(image.width), static_cast<uint32_t>(image.height)));
        const bool gone = part < 0 && point.x >= box.x0 && point.x <= box.x1 && point.y >= box.y0 && point.y <= box.y1;
        for (size_t i = 0; i < scores.size(); ++i) {
            if (!keep[i] && (gone || static_cast<int>(i) == part)) scores[i] = 0.0;
        }
    }
    const auto best = std::max_element(scores.begin(), scores.end());
    return best == scores.end() || *best == 0.0 ? -1 : static_cast<int>(best - scores.begin());
}

// 点所在的像素选没选中，按点的准确位置算；按像素中心算的话，很细的地方在不同大小上会不一样。
void setPoints(Bits& image, const float* logits, const std::vector<Point>& points) {
    for (const Point& point : points) {
        const float x = std::clamp(point.x * kLogitSize - 0.5f, 0.0f, kLogitSize - 1.0f), y = std::clamp(point.y * kLogitSize - 0.5f, 0.0f, kLogitSize - 1.0f);
        const int left = std::min(static_cast<int>(x), kLogitSize - 2), top = std::min(static_cast<int>(y), kLogitSize - 2);
        const auto across = [&](int line) {
            const float* row = logits + static_cast<size_t>(line) * kLogitSize + left;
            return row[0] + (row[1] - row[0]) * (x - left);
        };
        const Pixel at = pixelAt(point, static_cast<uint32_t>(image.width), static_cast<uint32_t>(image.height));
        image.row(at.y)[at.x] = across(top) + (across(top + 1) - across(top)) * (y - top) > 0.0f;
    }
}

// 选中了哪些像素：去掉碎块，补上小洞。boxed 是其中用户框住的那一块。
struct Decision {
    Bits inside, boxed;
};
Decision decided(const float* logits, uint32_t width, uint32_t height, const std::vector<Point>& points, const std::optional<subject::Box>& box) {
    Bits inside(static_cast<int>(width), static_cast<int>(height)), boxed(inside.width, inside.height);
    LogitRows rows(logits, {0, 0, width, height}, width, height, inside.width, inside.height);
    for (int y = 0; y < inside.height; ++y) {
        const float* row = rows.row(y);
        uint8_t* out = inside.row(y);
        for (int x = 0; x < inside.width; ++x) out[x] = row[x] > 0.0f;
    }
    // 不到一个像素大的东西会从像素之间漏掉，所以模型最有把握的那个值单独看，和点一样。
    const auto strongest = static_cast<int>(std::max_element(logits, logits + static_cast<size_t>(kLogitSize) * kLogitSize) - logits);
    setPoints(inside, logits, {{(strongest % kLogitSize + 0.5f) / kLogitSize, (strongest / kLogitSize + 0.5f) / kLogitSize, true}});
    setPoints(inside, logits, points);

    const double cell = cellSize(width, height);
    for (const uint8_t value : {uint8_t{1}, uint8_t{0}}) {  // 先去碎块，再补洞
        const Parts parts(inside, value, false);
        std::vector<uint8_t> keep(parts.areas.size());
        std::transform(parts.areas.begin(), parts.areas.end(), keep.begin(), [cell](int64_t area) { return area >= kSpeckCells * cell * cell; });
        if (value == 1 && box) {
            const int part = boxedPart(*box, inside, parts, points, keep);
            if (part >= 0) keep[part] = 1;
            for (const Run& run : parts.runs) {
                if (run.part == part) fill(boxed, run, 1);
            }
        }
        for (const Point& point : points) {
            const Pixel at = pixelAt(point, width, height);
            if (point.add == (value == 1) && inside.row(at.y)[at.x] == value) keep[parts.partAt(at)] = 1;
        }
        for (const Run& run : parts.runs) {
            if (!keep[run.part]) fill(inside, run, value ^ 1);
        }
    }
    return {std::move(inside), std::move(boxed)};
}

// 选中的像素里原始值最大的一个；没有选中时为空。
std::optional<Point> surestSelected(const Bits& image, const float* logits) {
    const auto width = static_cast<uint32_t>(image.width), height = static_cast<uint32_t>(image.height);
    LogitRows rows(logits, {0, 0, width, height}, width, height, image.width, image.height);
    std::optional<Point> surest;
    float highest = 0.0f;
    for (int y = 0; y < image.height; ++y) {
        const float* row = rows.row(y);
        for (int x = 0; x < image.width; ++x) {
            if (!image.row(y)[x] || (surest && row[x] <= highest)) continue;
            surest = Point{(x + 0.5f) / width, (y + 0.5f) / height, true};
            highest = row[x];
        }
    }
    return surest;
}

// 预览上定下的选区放大：四周的预览像素都一样就照它，不一样的地方是边缘，看原始值。
Bits enlarged(const Bits& preview, const float* logits, uint32_t width, uint32_t height) {
    const auto before = [](uint32_t at, uint32_t size, int from) { return static_cast<int>(std::floor((at + 0.5) * from / size - 0.5)); };
    const auto clamped = [](int at, int size) { return std::clamp(at, 0, size - 1); };
    std::vector<std::pair<int, int>> sides(width);
    for (uint32_t x = 0; x < width; ++x) {
        const int left = before(x, width, preview.width);
        sides[x] = {clamped(left, preview.width), clamped(left + 1, preview.width)};
    }
    Bits result(static_cast<int>(width), static_cast<int>(height));
    LogitRows rows(logits, {0, 0, width, height}, width, height, result.width, result.height);
    for (int y = 0; y < result.height; ++y) {
        const int top = before(static_cast<uint32_t>(y), height, preview.height);
        const uint8_t *above = preview.row(clamped(top, preview.height)), *below = preview.row(clamped(top + 1, preview.height));
        const float* row = rows.row(y);
        uint8_t* out = result.row(y);
        for (uint32_t x = 0; x < width; ++x) {
            const auto [left, right] = sides[x];
            const int selected = above[left] + above[right] + below[left] + below[right];
            out[x] = static_cast<uint8_t>(selected == 4 || (selected > 0 && row[x] > 0.0f));
        }
    }
    return result;
}

uint8_t toByte(float value) noexcept { return static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f); }

// 非零像素的外接框；全是 0 时宽高为 0。
Crop boundsOf(const std::vector<uint8_t>& values, uint32_t width, uint32_t height) noexcept {
    uint32_t x0 = width, x1 = 0, y0 = height, y1 = 0;
    const auto filled = [](uint8_t value) { return value != 0; };
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* row = values.data() + static_cast<size_t>(y) * width;
        const uint8_t* first = std::find_if(row, row + width, filled);
        if (first == row + width) continue;
        const uint8_t* last = row + width;
        while (!filled(last[-1])) --last;
        x0 = std::min(x0, static_cast<uint32_t>(first - row));
        x1 = std::max(x1, static_cast<uint32_t>(last - row));
        y0 = std::min(y0, y);
        y1 = y + 1;
    }
    return y1 == 0 ? Crop{} : Crop{x0, y0, x1 - x0, y1 - y0};
}

Crop widened(const Crop& area, uint32_t by, uint32_t width, uint32_t height) noexcept {
    const uint32_t x0 = area.x - std::min(area.x, by), y0 = area.y - std::min(area.y, by);
    return {x0, y0, std::min(width, area.x + area.width + by) - x0, std::min(height, area.y + area.height + by) - y0};
}

Crop joined(const Crop& a, const Crop& b) noexcept {
    const uint32_t x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    return {x0, y0, std::max(a.x + a.width, b.x + b.width) - x0, std::max(a.y + a.height, b.y + b.height) - y0};
}

// 一条边上的缩放：每个目标像素取来源里相邻的 taps 个。
struct Axis {
    int taps;
    std::vector<int> first;
    std::vector<float> weights;

    Axis(int source, int target) : first(static_cast<size_t>(target)) {
        const double step = static_cast<double>(source) / target;
        const bool shrink = step > 1.0;
        taps = std::min(source, shrink ? static_cast<int>(std::ceil(step)) + 1 : 2);
        for (int i = 0; i < target; ++i) {
            const double begin = i * step, center = std::clamp(begin + step / 2.0 - 0.5, 0.0, source - 1.0);
            first[i] = std::min(static_cast<int>(shrink ? begin : center), source - taps);
            for (int t = first[i]; t < first[i] + taps; ++t) {
                const double weight = shrink ? (std::min(t + 1.0, begin + step) - std::max<double>(t, begin)) / step : 1.0 - std::abs(t - center);
                weights.push_back(static_cast<float>(std::max(0.0, weight)));
            }
        }
    }
};

template <typename Value>
Plane<float> resized(const Value* source, int width, int height, int outWidth, int outHeight) {
    const Axis across(width, outWidth), down(height, outHeight);
    Plane<float> narrow(outWidth, height), result(outWidth, outHeight);
    eachRow(height, [&](int y) {
        const Value* in = source + static_cast<size_t>(y) * width;
        float* out = narrow.row(y);
        const float* weight = across.weights.data();
        for (int x = 0; x < outWidth; ++x) {
            for (int t = 0; t < across.taps; ++t) out[x] += *weight++ * static_cast<float>(in[across.first[x] + t]);
        }
    });
    eachRow(outHeight, [&](int y) {
        float* out = result.row(y);
        for (int t = 0; t < down.taps; ++t) {
            const float weight = down.weights[static_cast<size_t>(y) * down.taps + t];
            const float* in = narrow.row(down.first[y] + t);
            for (int x = 0; x < outWidth; ++x) out[x] += weight * in[x];
        }
    });
    return result;
}

MaskPixels shrunk(const MaskPixels& mask, uint32_t longEdge) {
    const double scale = static_cast<double>(longEdge) / std::max(mask.width, mask.height);
    const int width = std::max(1, static_cast<int>(std::lround(mask.width * scale)));
    const int height = std::max(1, static_cast<int>(std::lround(mask.height * scale)));
    const Plane<float> scaled = resized(mask.values.data(), static_cast<int>(mask.width), static_cast<int>(mask.height), width, height);
    MaskPixels result{static_cast<uint32_t>(width), static_cast<uint32_t>(height), std::vector<uint8_t>(scaled.values.size())};
    std::transform(scaled.values.begin(), scaled.values.end(), result.values.begin(), [](float value) { return toByte(value / 255.0f); });
    return result;
}

// 粗选区和细蒙版放在同一块范围里；裁切以外细蒙版没有看过，当作两张一致。
struct Pair {
    Bits coarse, fine;
    Plane<float> smooth, detail;

    Pair(const Selection& selection, const float* values, const Crop& crop, const Crop& area)
        : coarse(static_cast<int>(area.width), static_cast<int>(area.height)), fine(coarse.width, coarse.height),
          smooth(coarse.width, coarse.height), detail(coarse.width, coarse.height) {
        eachRow(coarse.height, [&](int y) {
            const size_t from = (static_cast<size_t>(area.y) + y) * selection.width + area.x;
            std::copy_n(selection.inside.data() + from, area.width, coarse.row(y));
            std::copy_n(selection.soft.data() + from, area.width, smooth.row(y));
            std::copy_n(coarse.row(y), area.width, fine.row(y));
            std::copy_n(smooth.row(y), area.width, detail.row(y));
            const uint32_t line = area.y + static_cast<uint32_t>(y) - crop.y;  // 在裁切上方时绕成很大的数
            if (line >= crop.height) return;
            const float* source = values + static_cast<size_t>(line) * crop.width;
            float* target = detail.row(y) + (crop.x - area.x);
            uint8_t* chosen = fine.row(y) + (crop.x - area.x);
            for (uint32_t x = 0; x < crop.width; ++x) {
                target[x] = source[x];
                chosen[x] = source[x] > 0.5f;
            }
        });
    }
};

template <typename Rule>
Bits combined(const Bits& a, const Bits& b, Rule rule) {
    Bits result(a.width, a.height);
    for (size_t i = 0; i < result.values.size(); ++i) result.values[i] = rule(a.values[i], b.values[i]);
    return result;
}

bool keepsCore(const Pair& pair, int64_t size, int radius) {
    Bits core = erode(pair.coarse, radius);
    // 细长的物体腐蚀后就没了，直接用整个物体。
    if (countOnes(core) < 0.1 * size) core = pair.coarse;
    const Bits kept = combined(core, pair.fine, [](uint8_t a, uint8_t b) { return static_cast<uint8_t>(a & b); });
    return countOnes(kept) >= kCoreShare * countOnes(core);
}

// 哪些地方听粗选区。
Bits coarseZone(const Pair& pair, double radius, int disc) {
    const Bits difference = combined(pair.coarse, pair.fine, [](uint8_t a, uint8_t b) { return static_cast<uint8_t>(a ^ b); });
    Bits zone = dilate(erode(difference, disc), disc);
    growInside(zone, difference, static_cast<int>(std::ceil(radius * kGrowth / 3.0)));

    // 细蒙版多出来的细节要从物体边上长出来，够不着物体的去掉；离物体和这些细节更远的淡影也不要。
    const Bits reach = dilate(pair.coarse, disc);
    Bits extra = combined(pair.fine, pair.coarse, [](uint8_t fine, uint8_t coarse) { return static_cast<uint8_t>(fine & ~coarse); });
    for (size_t i = 0; i < extra.values.size(); ++i) extra.values[i] &= static_cast<uint8_t>(zone.values[i] ^ 1);
    const Parts parts(extra, 1, true);
    std::vector<uint8_t> attached(parts.areas.size());
    for (const Run& run : parts.runs) {
        const uint8_t* row = reach.row(run.y);
        attached[run.part] |= std::memchr(row + run.x0, 1, static_cast<size_t>(run.x1 - run.x0)) != nullptr;
    }
    for (const Run& run : parts.runs) {
        if (attached[run.part]) continue;
        fill(extra, run, 0);
        fill(zone, run, 1);
    }
    const Bits around = dilate(extra, disc);
    for (size_t i = 0; i < zone.values.size(); ++i) zone.values[i] |= static_cast<uint8_t>((reach.values[i] | around.values[i]) ^ 1);
    return zone;
}

// 点落在差别上时，含它的那一块听点。差别分两种：细蒙版多出来的，和它缺掉的；只取同一种，
// 紧挨着的另一种往往是旁边的物体。
void hearPoints(const Pair& pair, const std::vector<Pixel>& places, const std::vector<Point>& points, double radius, double cell,
                Plane<float>& value) {
    const int reach = static_cast<int>(kPointReach * radius);
    const auto distance = [](const Pixel& a, int x, int y) { return (a.x - x) * (a.x - x) + (a.y - y) * (a.y - y); };
    Bits owner(value.width, value.height);  // 听第几个点，从 1 数起；同一块上有好几个点时听最近的
    bool heard[2] = {false, false};
    for (size_t i = 0; i < places.size(); ++i) {
        const Pixel at = places[i];
        if (at.x < 0 || at.y < 0 || at.x >= value.width || at.y >= value.height) continue;
        const uint8_t selected = pair.coarse.row(at.y)[at.x];
        if (selected == pair.fine.row(at.y)[at.x]) continue;
        const int left = std::max(0, at.x - reach), top = std::max(0, at.y - reach);
        Bits piece(std::min(value.width, at.x + reach + 1) - left, std::min(value.height, at.y + reach + 1) - top);
        for (int y = 0; y < piece.height; ++y) {
            const uint8_t* coarse = pair.coarse.row(top + y) + left;
            const uint8_t* fine = pair.fine.row(top + y) + left;
            for (int x = 0; x < piece.width; ++x) {
                piece.row(y)[x] = coarse[x] == selected && fine[x] != selected && distance(at, left + x, top + y) <= reach * reach;
            }
        }
        const Parts parts(piece, 1, true);
        const int part = parts.partAt({at.x - left, at.y - top});
        for (const Run& run : parts.runs) {
            if (run.part != part) continue;
            for (int x = left + run.x0; x < left + run.x1; ++x) {
                uint8_t& current = owner.row(top + run.y)[x];
                if (!current || distance(at, x, top + run.y) < distance(places[current - 1], x, top + run.y)) current = static_cast<uint8_t>(i + 1);
            }
        }
        heard[points[i].add ? 1 : 0] = true;
    }
    const double edge = std::max(1.0, 0.5 * cell);
    for (const bool add : {true, false}) {
        if (!heard[add ? 1 : 0]) continue;
        Bits mine(value.width, value.height);
        for (size_t i = 0; i < mine.values.size(); ++i) mine.values[i] = owner.values[i] && points[owner.values[i] - 1].add == add;
        const Plane<float> weight = blur(dilate(mine, std::max(1, static_cast<int>(std::lround(edge)))), edge);
        for (size_t i = 0; i < value.values.size(); ++i) {
            if (weight.values[i] == 0.0f) continue;
            const float smooth = pair.smooth.values[i], detail = pair.detail.values[i];
            float& out = value.values[i];
            // 这一块里点说了算：柔化会把细丝和尖角拉到一半以下（或以上），点了会像没点一样。
            if (mine.values[i]) out = add ? std::max({smooth, detail, kJustSelected}) : std::min({smooth, detail, kJustUnselected});
            else if (!owner.values[i]) out += ((add ? std::max(smooth, detail) : std::min(smooth, detail)) - out) * weight.values[i];
        }
    }
}

}

bool Selection::empty() const noexcept { return std::memchr(inside.data(), 1, inside.size()) == nullptr; }

MaskPixels Selection::pixels() const {
    MaskPixels result{width, height, std::vector<uint8_t>(soft.size())};
    std::transform(soft.begin(), soft.end(), result.values.begin(), toByte);
    return result;
}

PreviewSize previewSize(uint32_t width, uint32_t height) noexcept {
    const double scale = std::min(1.0, static_cast<double>(kPreviewLongEdge) / std::max(width, height));
    const auto side = [scale](uint32_t full) { return std::max(1u, static_cast<uint32_t>(std::lround(full * scale))); };
    return {side(width), side(height)};
}

Selection tidy(const float* logits, uint32_t width, uint32_t height, const std::vector<Point>& points, const std::optional<subject::Box>& box) {
    const PreviewSize small = previewSize(width, height);
    const Decision decision = decided(logits, small.width, small.height, points, box);
    const Bits& preview = decision.inside;
    const std::optional<Point> boxed = surestSelected(decision.boxed, logits);
    Bits inside = small.width == width && small.height == height ? preview : enlarged(preview, logits, width, height);
    const auto sameAsPreview = [&](const Point& point) {
        const Pixel from = pixelAt(point, small.width, small.height), to = pixelAt(point, width, height);
        inside.row(to.y)[to.x] = preview.row(from.y)[from.x];
    };
    std::vector<Point> held = points;
    if (boxed) held.push_back(*boxed);
    std::for_each(held.begin(), held.end(), sameAsPreview);

    const double cell = cellSize(width, height);
    Plane<float> soft = blur(inside, softness(cell));
    keepSides(inside, held, cell, soft);
    if (*std::max_element(soft.values.begin(), soft.values.end()) < kJustSelected) {  // 选中的太细小，一处都看不出来
        if (const auto surest = surestSelected(preview, logits)) {
            sameAsPreview(*surest);
            keepSides(inside, {*surest}, cell, soft);
        }
    }
    return {width, height, std::move(inside.values), std::move(soft.values), boxed};
}

bool belongsTo(const Selection& coarse, const float* instance, const Crop& crop) noexcept {
    int64_t size = 0, shared = 0;
    for (uint32_t y = 0; y < crop.height; ++y) {
        const uint8_t* selected = coarse.inside.data() + static_cast<size_t>(crop.y + y) * coarse.width + crop.x;
        const float* row = instance + static_cast<size_t>(y) * crop.width;
        for (uint32_t x = 0; x < crop.width; ++x) {
            const int chosen = row[x] > 0.5f;
            size += chosen;
            shared += chosen & selected[x];
        }
    }
    const int64_t whole = std::accumulate(coarse.inside.begin(), coarse.inside.end(), int64_t{0});
    return shared * 2 > size || shared * 2 > whole;
}

std::vector<float> fitToCrop(const float* network, int size, const Crop& crop) {
    return resized(network, size, size, static_cast<int>(crop.width), static_cast<int>(crop.height)).values;
}

void mendPhotoBorder(float* logits, const Selection& coarse, const Crop& crop) noexcept {
    const auto pixel = [](int cell, uint32_t start, uint32_t length) { return start + static_cast<uint32_t>((cell + 0.5) * length / kLogitSize); };
    const auto mend = [&](int x, int y, uint32_t pictureX, uint32_t pictureY, int inward) {
        float& logit = logits[y * kLogitSize + x];
        if (coarse.inside[static_cast<size_t>(pictureY) * coarse.width + pictureX]) logit = std::max(logit, (&logit)[inward]);
    };
    constexpr int kLast = kLogitSize - 1;
    for (int i = 0; i < kLogitSize; ++i) {
        const uint32_t x = pixel(i, crop.x, crop.width), y = pixel(i, crop.y, crop.height);
        if (crop.y == 0u) mend(i, 0, x, 0u, kLogitSize);
        if (crop.y + crop.height == coarse.height) mend(i, kLast, x, coarse.height - 1u, -kLogitSize);
        if (crop.x == 0u) mend(0, i, 0u, y, 1);
        if (crop.x + crop.width == coarse.width) mend(kLast, i, coarse.width - 1u, y, -1);
    }
}

std::optional<MaskPixels> refineEdges(const Selection& coarse, const float* fine, const Crop& crop,
                                      const std::vector<Point>& points) {
    const Crop selected = boundsOf(coarse.inside, coarse.width, coarse.height);
    if (selected.width == 0) return std::nullopt;
    const double cell = cellSize(coarse.width, coarse.height);
    // 只算有东西的范围。四周的一圈 0 让形态学的结果和算整张照片时相同。
    const Crop area = widened(joined(selected, crop), static_cast<uint32_t>(blurRadius(softness(cell))), coarse.width, coarse.height);
    const Pair pair(coarse, fine, crop, area);
    const int64_t size = countOnes(pair.coarse);
    const double radius = std::max(2.0, std::min(kThickCells * cell, kThickShare * std::sqrt(static_cast<double>(size))));
    const int disc = static_cast<int>(std::lround(radius));
    if (!keepsCore(pair, size, disc)) return std::nullopt;

    const double edge = std::max(1.0, 0.5 * cell);
    Plane<float> value = blur(dilate(coarseZone(pair, radius, disc), static_cast<int>(std::lround(edge))), edge);
    eachRow(value.height, [&](int y) {
        float* out = value.row(y);
        const float* smooth = pair.smooth.row(y);
        const float* detail = pair.detail.row(y);
        for (int x = 0; x < value.width; ++x) out[x] = detail[x] + (smooth[x] - detail[x]) * out[x];
    });
    std::vector<Point> heard = points;
    if (coarse.boxed) heard.push_back(*coarse.boxed);
    std::vector<Pixel> places;
    for (const Point& point : heard) {
        const Pixel at = pixelAt(point, coarse.width, coarse.height);
        places.push_back({at.x - static_cast<int>(area.x), at.y - static_cast<int>(area.y)});
    }
    hearPoints(pair, places, heard, radius, cell, value);

    MaskPixels result{coarse.width, coarse.height, std::vector<uint8_t>(coarse.inside.size())};
    for (int y = 0; y < value.height; ++y) {
        std::transform(value.row(y), value.row(y) + value.width,
                       result.values.begin() + static_cast<std::ptrdiff_t>((static_cast<size_t>(area.y) + y) * coarse.width + area.x), toByte);
    }
    return result;
}

StoreStatus store(const MaskPixels& mask, const StorageLimits& limits, StoredMask& out) {
    const uint32_t longest = std::max(mask.width, mask.height);
    constexpr uint32_t kSmallest = kStoredLongEdges[std::size(kStoredLongEdges) - 1];
    for (const uint32_t edge : kStoredLongEdges) {
        const MaskPixels whole = edge < longest ? shrunk(mask, edge) : mask;
        Crop part{0, 0, whole.width, whole.height};
        if (limits.canStoreRect) {
            const Crop used = boundsOf(whole.values, whole.width, whole.height);
            if (used.width > 0) part = widened(used, kStoredZeros, whole.width, whole.height);
        }
        // 只能存整张时，每个物体最多用剩余像素的一半，免得前几个把额度用完；最小的一档只要放得下就存。
        const bool share = !limits.canStoreRect && edge > kSmallest;
        if (static_cast<uint64_t>(part.width) * part.height > limits.freePixels / (share ? 2u : 1u)) continue;
        std::string data;
        const uint8_t* origin = whole.values.data() + static_cast<size_t>(part.y) * whole.width + part.x;
        const RasterMaskEncodeStatus status = encodeRasterMask(origin, part.width, part.height, whole.width, data);
        if (status == RasterMaskEncodeStatus::TooLarge || (status == RasterMaskEncodeStatus::Ok && data.size() > limits.freeChars)) continue;
        if (status != RasterMaskEncodeStatus::Ok) return StoreStatus::Failed;
        out.width = part.width;
        out.height = part.height;
        out.rect[0] = static_cast<float>(part.x) / whole.width;
        out.rect[1] = static_cast<float>(part.y) / whole.height;
        out.rect[2] = static_cast<float>(part.x + part.width) / whole.width;
        out.rect[3] = static_cast<float>(part.y + part.height) / whole.height;
        out.data = std::move(data);
        out.pixels.clear();
        for (uint32_t y = 0; y < part.height; ++y) {
            const uint8_t* row = origin + static_cast<size_t>(y) * whole.width;
            out.pixels.insert(out.pixels.end(), row, row + part.width);
        }
        return StoreStatus::Ok;
    }
    return StoreStatus::TooLarge;
}

}
