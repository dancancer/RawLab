#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

// 按 DNG 规范拼 OpcodeList2/3 的字节，并给出规范公式算出的增益，供测试对照。
namespace rawlab::test::dng {

using Bytes = std::vector<uint8_t>;

struct GainMap {
    int32_t top = 0, left = 0, bottom = 0, right = 0;
    uint32_t plane = 0, planes = 1, rowPitch = 1, colPitch = 1;
    uint32_t rows = 1, cols = 1;
    double rowSpacing = 1, colSpacing = 1, rowOrigin = 0, colOrigin = 0;
    uint32_t mapPlanes = 1;
    std::vector<float> gains{1};
};

inline void putInteger(Bytes& out, uint64_t value, int bytes) {
    for (int shift = (bytes - 1) * 8; shift >= 0; shift -= 8) out.push_back(uint8_t(value >> shift));
}

inline void put(Bytes& out, uint32_t value) { putInteger(out, value, 4); }

inline void put(Bytes& out, float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    putInteger(out, bits, 4);
}

inline void put(Bytes& out, double value) {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    putInteger(out, bits, 8);
}

inline Bytes payload(const GainMap& map) {
    Bytes out;
    for (int32_t edge : {map.top, map.left, map.bottom, map.right}) put(out, uint32_t(edge));
    for (uint32_t value : {map.plane, map.planes, map.rowPitch, map.colPitch, map.rows, map.cols}) put(out, value);
    for (double value : {map.rowSpacing, map.colSpacing, map.rowOrigin, map.colOrigin}) put(out, value);
    put(out, map.mapPlanes);
    for (float gain : map.gains) put(out, gain);
    return out;
}

struct Opcode {
    uint32_t id = 9;
    Bytes data;
    Opcode(const GainMap& map) : data(payload(map)) {}
    Opcode(uint32_t code, Bytes bytes) : id(code), data(std::move(bytes)) {}
};

inline Bytes opcodeList(const std::vector<Opcode>& opcodes) {
    Bytes out;
    put(out, uint32_t(opcodes.size()));
    for (const auto& opcode : opcodes) {
        put(out, opcode.id);
        put(out, uint32_t(0x01030000));
        put(out, uint32_t(0));
        put(out, uint32_t(opcode.data.size()));
        out.insert(out.end(), opcode.data.begin(), opcode.data.end());
    }
    return out;
}

// 规范公式：像素中心除以 ActiveArea 尺寸得到相对位置，再换成格点序号，双线性插值，越界取边缘。
inline double referenceGain(const GainMap& map, int mapPlane, double row, double col, int activeWidth, int activeHeight) {
    const auto locate = [](double position, double size, double origin, double spacing, uint32_t count) {
        double index = ((position + 0.5) / size - origin) / spacing;
        if (index < 0) index = 0;
        if (index > count - 1.0) index = count - 1.0;
        return index;
    };
    const double v = locate(row, activeHeight, map.rowOrigin, map.rowSpacing, map.rows);
    const double h = locate(col, activeWidth, map.colOrigin, map.colSpacing, map.cols);
    const uint32_t r0 = uint32_t(v), c0 = uint32_t(h);
    const uint32_t r1 = r0 + 1 < map.rows ? r0 + 1 : r0, c1 = c0 + 1 < map.cols ? c0 + 1 : c0;
    const auto point = [&](uint32_t r, uint32_t c) {
        return double(map.gains[(size_t(r) * map.cols + c) * map.mapPlanes + size_t(mapPlane)]);
    };
    const double fv = v - r0, fh = h - c0;
    return (point(r0, c0) * (1 - fh) + point(r0, c1) * fh) * (1 - fv) +
        (point(r1, c0) * (1 - fh) + point(r1, c1) * fh) * fv;
}

// 四角亮、中间不变的碗形校正；channel 让各通道的幅度不同，像真实相机一样带颜色。
inline GainMap bowl(int activeWidth, int activeHeight, uint32_t mapPlanes, const std::vector<double>& strength,
                    uint32_t rows = 9, uint32_t cols = 11) {
    GainMap map;
    map.bottom = activeHeight;
    map.right = activeWidth;
    map.planes = mapPlanes;
    map.rows = rows;
    map.cols = cols;
    map.rowSpacing = 1.0 / (rows - 1);
    map.colSpacing = 1.0 / (cols - 1);
    map.mapPlanes = mapPlanes;
    map.gains.clear();
    for (uint32_t r = 0; r < rows; ++r)
        for (uint32_t c = 0; c < cols; ++c) {
            const double y = 2.0 * r / (rows - 1) - 1, x = 2.0 * c / (cols - 1) - 1;
            for (uint32_t p = 0; p < mapPlanes; ++p)
                map.gains.push_back(float(1 + strength[p] * (x * x + y * y) / 2));
        }
    return map;
}

// 列表 2 的惯例：每个 Bayer 位置一条，隔行隔列。strength 按 (行 % 2) * 2 + 列 % 2 排列。
inline std::vector<Opcode> bayerBowls(int activeWidth, int activeHeight, const std::vector<double>& strength) {
    std::vector<Opcode> list;
    for (int slot = 0; slot < 4; ++slot) {
        auto map = bowl(activeWidth, activeHeight, 1, {strength[size_t(slot)]});
        map.top = slot / 2;
        map.left = slot % 2;
        map.rowPitch = map.colPitch = 2;
        list.emplace_back(map);
    }
    return list;
}

}
