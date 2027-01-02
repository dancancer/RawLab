#include "codecs/raw/dng_gain_map.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace sony2fuji {

namespace {

constexpr uint32_t kGainMapOpcode = 9;
// 真实文件最高约 4.5 倍。超过 6 档的图不是亮度校正，按损坏处理，也避免后面的浮点溢出。
constexpr float kMaxGain = 64.0f;
// 全部接近 1 的图（部分相机会写）等于没有校正，不应顶替用户打开的镜头暗角。
constexpr float kIdentityTolerance = 1e-3f;
// 正常文件一到四条。每个像素都要遍历所有层，恶意文件不能靠堆条目拖住渲染。
constexpr size_t kMaxLayers = 8;

class BigEndianReader {
public:
    explicit BigEndianReader(const DngOpcodeBytes& bytes)
        : data_(static_cast<const uint8_t*>(bytes.data)), size_(bytes.data ? bytes.size : 0) {}

    size_t remaining() const { return size_ - position_; }

    bool take(size_t count, BigEndianReader& part) {
        if (count > remaining()) return false;
        part = BigEndianReader({data_ + position_, count});
        position_ += count;
        return true;
    }
    bool u32(uint32_t& value) {
        uint64_t bits = 0;
        if (!integer(4, bits)) return false;
        value = static_cast<uint32_t>(bits);
        return true;
    }
    bool i32(int64_t& value) {
        uint32_t bits = 0;
        if (!u32(bits)) return false;
        value = bits < 0x80000000u ? int64_t(bits) : int64_t(bits) - (int64_t(1) << 32);
        return true;
    }
    bool f32(float& value) {
        uint32_t bits = 0;
        if (!u32(bits)) return false;
        std::memcpy(&value, &bits, sizeof(value));
        return std::isfinite(value);
    }
    // 间距与原点是画面的比例，正常不超过 1；上限只为了让归一化系数不溢出。
    bool f64(double& value) {
        uint64_t bits = 0;
        if (!integer(8, bits)) return false;
        std::memcpy(&value, &bits, sizeof(value));
        return std::isfinite(value) && std::abs(value) <= 1e6;
    }

private:
    bool integer(size_t count, uint64_t& value) {
        if (count > remaining()) return false;
        for (size_t i = 0; i < count; ++i) value = (value << 8) | data_[position_ + i];
        position_ += count;
        return true;
    }

    const uint8_t* data_;
    size_t size_;
    size_t position_ = 0;
};

// 一条 GainMap 的几何；几何相同、作用位置不重叠的条目可以合并成一层。
struct GridShape {
    uint32_t rows = 0, cols = 0;
    double rowSpacing = 1, colSpacing = 1, rowOrigin = 0, colOrigin = 0;
    bool operator==(const GridShape& other) const {
        return rows == other.rows && cols == other.cols && rowSpacing == other.rowSpacing &&
            colSpacing == other.colSpacing && rowOrigin == other.rowOrigin && colOrigin == other.colOrigin;
    }
};

// 合并前按四个位置分开记：Bayer 是 2x2 位置，其他输入是红、绿、蓝、绿。
struct Grid {
    GridShape shape;
    std::vector<std::array<float, 4>> points;
    std::array<bool, 4> used{};
};

struct Area {
    int64_t top = 0, left = 0, bottom = 0, right = 0;
    uint32_t plane = 0, planes = 0, rowPitch = 0, colPitch = 0;
};

enum class Stage { Two, Three };

bool readArea(BigEndianReader& in, Area& area) {
    return in.i32(area.top) && in.i32(area.left) && in.i32(area.bottom) && in.i32(area.right) &&
        in.u32(area.plane) && in.u32(area.planes) && in.u32(area.rowPitch) && in.u32(area.colPitch) &&
        area.planes >= 1 && area.rowPitch >= 1 && area.colPitch >= 1;
}

bool readShape(BigEndianReader& in, GridShape& shape) {
    if (!in.u32(shape.rows) || !in.u32(shape.cols) || !in.f64(shape.rowSpacing) || !in.f64(shape.colSpacing) ||
        !in.f64(shape.rowOrigin) || !in.f64(shape.colOrigin) || !shape.rows || !shape.cols) return false;
    // 只有一个点的方向没有间距可言，与 DNG SDK 一样改成固定值。
    if (shape.rows == 1) { shape.rowSpacing = 1; shape.rowOrigin = 0; }
    if (shape.cols == 1) { shape.colSpacing = 1; shape.colOrigin = 0; }
    return shape.rowSpacing >= 1e-6 && shape.colSpacing >= 1e-6;
}

// 校正必须盖住整个输出画面。隔行隔列的条目在四周允许差一行或一列。
bool coversPicture(const Area& area, const DngGainLayout& layout) {
    if (area.bottom <= area.top || area.right <= area.left) return area.rowPitch == 1 && area.colPitch == 1;
    const int64_t rowSlack = area.rowPitch - 1, colSlack = area.colPitch - 1;
    return area.top <= layout.top + rowSlack && area.left <= layout.left + colSlack &&
        area.bottom >= int64_t(layout.top) + layout.height - rowSlack &&
        area.right >= int64_t(layout.left) + layout.width - colSlack;
}

class GridCollector {
public:
    explicit GridCollector(const DngGainLayout& layout) : layout_(layout) {}

    bool addList(const DngOpcodeBytes& bytes, Stage stage) {
        if (!bytes.data || !bytes.size) return true;
        BigEndianReader in(bytes);
        uint32_t count = 0;
        if (!in.u32(count)) return false;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t id = 0, version = 0, flags = 0, size = 0;
            BigEndianReader payload(DngOpcodeBytes{});
            if (!in.u32(id) || !in.u32(version) || !in.u32(flags) || !in.u32(size) || !in.take(size, payload))
                return false;
            if (id == kGainMapOpcode && !addGainMap(payload, stage)) return false;
        }
        return in.remaining() == 0;
    }

    const std::vector<Grid>& grids() const { return grids_; }

private:
    // 返回这条校正在四个位置上各用哪一层数据；-1 表示不作用。
    bool resolvePlanes(const Area& area, Stage stage, uint32_t mapPlanes, std::array<int64_t, 4>& planes) const {
        planes.fill(-1);
        const bool mosaic = layout_.mosaic && stage == Stage::Two;
        const uint32_t imagePlanes = mosaic ? 1u : uint32_t(layout_.colors);
        const auto source = [&](uint32_t plane) -> int64_t {
            const bool covered = plane >= area.plane && plane < imagePlanes &&
                uint64_t(plane) < uint64_t(area.plane) + area.planes;
            return covered ? int64_t(std::min(plane, mapPlanes - 1)) : -1;
        };
        if (area.rowPitch == 1 && area.colPitch == 1) {
            for (int slot = 0; slot < 4; ++slot) {
                const int channel = layout_.colors == 1 ? 0 : slot == 3 ? 1 : slot;
                planes[slot] = source(mosaic ? 0u : uint32_t(slotChannel(slot, channel)));
            }
            return true;
        }
        if (!mosaic || layout_.bayer[0] < 0 || area.rowPitch > 2 || area.colPitch > 2) return false;
        for (int slot = 0; slot < 4; ++slot) {
            const bool row = area.rowPitch == 1 || ((area.top % 2) + 2) % 2 == slot / 2;
            const bool col = area.colPitch == 1 || ((area.left % 2) + 2) % 2 == slot % 2;
            if (row && col) planes[slot] = source(0);
        }
        return true;
    }

    int slotChannel(int slot, int fallback) const { return layout_.bayer[0] < 0 ? fallback : layout_.bayer[slot]; }

    bool addGainMap(BigEndianReader& in, Stage stage) {
        Area area;
        GridShape shape;
        uint32_t mapPlanes = 0;
        if (!readArea(in, area) || !readShape(in, shape) || !in.u32(mapPlanes) || !mapPlanes) return false;
        const uint64_t values = in.remaining() / sizeof(float);
        const uint64_t points = uint64_t(shape.rows) * shape.cols;
        if (points > values || points * mapPlanes != values || values * sizeof(float) != in.remaining()) return false;
        std::array<int64_t, 4> planes{};
        if (!resolvePlanes(area, stage, mapPlanes, planes)) return false;

        std::vector<float> gains(static_cast<size_t>(values));
        bool identity = true;
        for (float& gain : gains) {
            if (!in.f32(gain) || gain <= 0 || gain > kMaxGain) return false;
            identity = identity && std::abs(gain - 1) <= kIdentityTolerance;
        }
        if (identity) return true;
        if (!coversPicture(area, layout_)) return false;

        // 两条都作用在同一位置时要各自插值再相乘，不能先乘格点，所以另起一层。
        auto grid = std::find_if(grids_.begin(), grids_.end(), [&](const Grid& g) {
            for (int slot = 0; slot < 4; ++slot) if (g.used[slot] && planes[slot] >= 0) return false;
            return g.shape == shape;
        });
        if (grid == grids_.end()) {
            if (grids_.size() == kMaxLayers) return false;
            grids_.push_back({shape, std::vector<std::array<float, 4>>(static_cast<size_t>(points), {1, 1, 1, 1}), {}});
            grid = grids_.end() - 1;
        }
        for (int slot = 0; slot < 4; ++slot) {
            if (planes[slot] < 0) continue;
            grid->used[slot] = true;
            for (size_t point = 0; point < grid->points.size(); ++point)
                grid->points[point][slot] = gains[point * mapPlanes + size_t(planes[slot])];
        }
        return true;
    }

    const DngGainLayout& layout_;
    std::vector<Grid> grids_;
};

bool validLayout(const DngGainLayout& layout) {
    const bool noBayer = std::all_of(layout.bayer.begin(), layout.bayer.end(), [](int c) { return c == -1; });
    auto sorted = layout.bayer;
    std::sort(sorted.begin(), sorted.end());
    const bool bayer = layout.mosaic && sorted == std::array<int, 4>{0, 1, 1, 2};
    return (layout.colors == 1 || layout.colors == 3) && (noBayer || (bayer && layout.colors == 3)) &&
        layout.width > 0 && layout.height > 0 && layout.left >= 0 && layout.top >= 0 &&
        int64_t(layout.left) + layout.width <= layout.activeWidth &&
        int64_t(layout.top) + layout.height <= layout.activeHeight;
}

// 两个绿色位置取平均：去马赛克之后只有一个绿色通道。
std::array<float, 3> mergeSlots(const std::array<float, 4>& slots, const DngGainLayout& layout) {
    if (layout.colors == 1) return {slots[0], slots[0], slots[0]};
    if (layout.bayer[0] < 0) return {slots[0], (slots[1] + slots[3]) * .5f, slots[2]};
    std::array<float, 3> merged{};
    for (int slot = 0; slot < 4; ++slot)
        merged[layout.bayer[slot]] += slots[slot] * (layout.bayer[slot] == 1 ? .5f : 1.f);
    return merged;
}

// 位置落在第几个格点之后、占多少；NaN 与越界都落到边缘。
std::pair<int, float> locate(double index, int count) {
    if (!(index > 0)) return {0, 0.f};
    if (index >= count - 1) return {count - 1, 0.f};
    const int base = int(index);
    return {base, float(index - base)};
}

} // namespace

std::shared_ptr<const DngGainMap> DngGainMap::parse(
    const DngOpcodeBytes& list2, const DngOpcodeBytes& list3, const DngGainLayout& layout) {
    if (!validLayout(layout)) return nullptr;
    GridCollector collector(layout);
    if (!collector.addList(list2, Stage::Two) || !collector.addList(list3, Stage::Three) ||
        collector.grids().empty()) return nullptr;

    auto map = std::make_shared<DngGainMap>();
    map->width_ = layout.width;
    map->height_ = layout.height;
    for (const Grid& grid : collector.grids()) {
        Layer layer;
        layer.rows = int(grid.shape.rows);
        layer.cols = int(grid.shape.cols);
        layer.rowScale = 1 / (layout.activeHeight * grid.shape.rowSpacing);
        layer.colScale = 1 / (layout.activeWidth * grid.shape.colSpacing);
        layer.rowOffset = (layout.top + .5) * layer.rowScale - grid.shape.rowOrigin / grid.shape.rowSpacing;
        layer.colOffset = (layout.left + .5) * layer.colScale - grid.shape.colOrigin / grid.shape.colSpacing;
        layer.points.reserve(grid.points.size());
        float peak = 0;
        for (const auto& slots : grid.points) {
            layer.points.push_back(mergeSlots(slots, layout));
            const auto& gain = layer.points.back();
            peak = std::max({peak, gain[0], gain[1], gain[2]});
        }
        map->maximum_ *= peak;
        map->layers_.push_back(std::move(layer));
    }
    if (!(map->maximum_ > 0) || map->maximum_ > kMaxGain) return nullptr;
    return map;
}

std::array<float, 3> DngGainMap::at(float x, float y) const {
    std::array<float, 3> gain{1, 1, 1};
    for (const Layer& layer : layers_) {
        const auto [row, rowPart] = locate(y * layer.rowScale + layer.rowOffset, layer.rows);
        const auto [col, colPart] = locate(x * layer.colScale + layer.colOffset, layer.cols);
        const auto* top = layer.points.data() + size_t(row) * layer.cols + col;
        const auto* bottom = rowPart > 0 ? top + layer.cols : top;
        const int next = colPart > 0 ? 1 : 0;
        for (int c = 0; c < 3; ++c) {
            const float upper = top[0][c] + (top[next][c] - top[0][c]) * colPart;
            const float lower = bottom[0][c] + (bottom[next][c] - bottom[0][c]) * colPart;
            gain[c] *= upper + (lower - upper) * rowPart;
        }
    }
    return gain;
}

namespace {
LensCorrectionOptions effectiveCameraLensOptions(
    LensCorrectionOptions options,
    bool mosaicRedTcaApplied,
    bool mosaicBlueTcaApplied,
    int channels
) noexcept {
    // 红蓝均已马赛克对齐时：若无畸变校正仍保留 tca=true 以照常查询镜头库、填充 profile 并校验手动 profileID，但关掉 autoCrop 免去无谓边界搜索；
    // 若同时开启畸变校正则只需向 lensfun 请求畸变/暗角，照样会完成镜头库查询与手动 profileID 校验。
    if (channels == 3 && mosaicRedTcaApplied && mosaicBlueTcaApplied) {
        if (options.distortion) {
            options.tca = false;
        } else {
            options.autoCrop = false;
        }
    }
    return options;
}
}

CameraCorrection::CameraCorrection(std::shared_ptr<const LensCorrectionDatabase> database,
    const LensMetadata& metadata, const LensCorrectionOptions& options, int width, int height, int channels,
    std::shared_ptr<const DngGainMap> fileGain, const std::array<float, 3>& wbUsed,
    bool mosaicRedTcaApplied, bool mosaicBlueTcaApplied)
    : lens_(std::move(database), metadata,
            effectiveCameraLensOptions(options, mosaicRedTcaApplied, mosaicBlueTcaApplied, channels),
            width, height, channels),
      report_(lens_.report()), fileGain_(std::move(fileGain)),
      lensVignetting_(report_.appliedVignetting && !fileGain_),
      lensAppliedTca_(report_.appliedTCA),
      mosaicRedTcaApplied_(channels == 3 && mosaicRedTcaApplied),
      mosaicBlueTcaApplied_(channels == 3 && mosaicBlueTcaApplied) {
    const bool bothMosaicTca = mosaicRedTcaApplied_ && mosaicBlueTcaApplied_;
    lensTca_ = lensAppliedTca_ && !bothMosaicTca;
    hasGeometry_ = report_.appliedDistortion || lensTca_;
    if (!report_.appliedDistortion && bothMosaicTca) {
        report_.cropScale = 1.0f;
    }
    if (fileGain_) {
        // 半尺寸解码的一个像素是全尺寸的 2x2。
        step_ = width == fileGain_->width() ? 1.f : 2.f;
        white_ = *std::min_element(wbUsed.begin(), wbUsed.end());
        if (options.vignetting) {
            // 用户要的暗角校正已由文件完成，镜头库里有没有这支镜头都算成功。
            report_.appliedVignetting = true;
            if (!options.distortion && !options.tca) {
                report_.state = LensCorrectionState::Matched;
            }
        }
    }
    if (mosaicRedTcaApplied_ || mosaicBlueTcaApplied_) {
        const bool invalidManualProfile = !options.profileID.empty() && report_.profile.id.empty();
        const bool hardFailure = invalidManualProfile ||
            report_.state == LensCorrectionState::UnsupportedInput ||
            report_.state == LensCorrectionState::EmbeddedGeometry;
        const bool tcaCovered = !hardFailure && options.tca && channels == 3 &&
            (mosaicRedTcaApplied_ || lensAppliedTca_) && (mosaicBlueTcaApplied_ || lensAppliedTca_);
        report_.appliedTCA = tcaCovered;
        if (tcaCovered) {
            const bool distortionOk = !options.distortion || report_.appliedDistortion;
            const bool tcaOk = !options.tca || report_.appliedTCA;
            const bool vignettingOk = !options.vignetting || report_.appliedVignetting;
            if (distortionOk && tcaOk && vignettingOk) {
                report_.state = LensCorrectionState::Matched;
            }
        }
    }
}

void CameraCorrection::map(int x, int y, int width, int height, float* coordinates) const {
    if (!hasGeometry_) {
        for (int row = 0; row < height; ++row) {
            for (int col = 0; col < width; ++col) {
                for (int c = 0; c < 3; ++c) {
                    *coordinates++ = float(x + col);
                    *coordinates++ = float(y + row);
                }
            }
        }
        return;
    }
    lens_.map(x, y, width, height, coordinates);
    if (!lensAppliedTca_ || (!mosaicRedTcaApplied_ && !mosaicBlueTcaApplied_)) return;
    const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    for (size_t i = 0; i < pixels; ++i) {
        float* c = coordinates + i * 6;
        if (mosaicRedTcaApplied_) {
            c[0] = c[2];
            c[1] = c[3];
        }
        if (mosaicBlueTcaApplied_) {
            c[4] = c[2];
            c[5] = c[3];
        }
    }
}

std::array<float, 3> CameraCorrection::fileGains(int col, int row, const float* coordinates,
    const std::array<float, 3>& camera, float scale) const {
    const auto at = [&](float x, float y) {
        return step_ == 1 ? fileGain_->at(x, y) : fileGain_->at(x * step_ + .5f, y * step_ + .5f);
    };
    std::array<float, 3> gain = at(coordinates ? coordinates[0] : float(col), coordinates ? coordinates[1] : float(row));
    if (coordinates && lensTca_) {
        gain[1] = at(coordinates[2], coordinates[3])[1];
        gain[2] = at(coordinates[4], coordinates[5])[2];
    }
    // LibRaw 已把过曝像素压成中性白，再按通道乘不同的增益会让四角的白色偏红。
    // 中性的画面在最亮通道到达过曝线时，最暗通道正好在 low / high 处；从这里到过曝线，
    // 三个通道逐渐改用同一个最大增益。没过曝的亮部不截断，每个通道也只增不减。
    const float high = std::max({gain[0], gain[1], gain[2]});
    const float low = std::min({gain[0], gain[1], gain[2]});
    const float level = std::min({camera[0], camera[1], camera[2]}) * scale;
    if (!(high > low) || !(level * high > white_ * low)) return gain;
    const float start = white_ * low / high;
    const float amount = std::min((level - start) / (white_ - start), 1.f);
    for (float& value : gain) value += (high - value) * amount;
    return gain;
}

} // namespace sony2fuji
