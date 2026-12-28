#pragma once

#include <QJsonObject>
#include <QVariantList>
#include <QVariantMap>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rawlab {

inline constexpr size_t kSpotHealMaxItems = 128u;
inline constexpr size_t kSpotHealMaxPointsPerStroke = 256u;
inline constexpr size_t kSpotHealMaxTotalPoints = 8192u;
inline constexpr size_t kSpotHealMaxIdBytes = 64u;
inline constexpr float kSpotHealMinRadius = 0.0005f;
inline constexpr float kSpotHealMaxRadius = 0.25f;

enum class SpotHealMode : uint8_t {
    Heal = 0u,
    Clone = 1u
};

enum class SpotHealShape : uint8_t {
    Circle = 0u,
    Stroke = 1u
};

enum class SpotHealSourceMode : uint8_t {
    Auto = 0u,
    Manual = 1u
};

struct SpotHealPoint {
    float x = 0.5f;
    float y = 0.5f;

    bool operator==(const SpotHealPoint& other) const noexcept;
    bool operator!=(const SpotHealPoint& other) const noexcept { return !(*this == other); }
};

struct SpotHealItemState {
    std::string id;
    SpotHealMode mode = SpotHealMode::Heal;
    SpotHealShape shape = SpotHealShape::Circle;
    SpotHealSourceMode sourceMode = SpotHealSourceMode::Auto;
    bool enabled = true;
    float radius = 0.018f;
    float feather = 50.0f;
    float opacity = 100.0f;
    SpotHealPoint target{0.5f, 0.5f};
    SpotHealPoint source{0.5f, 0.5f};
    std::vector<SpotHealPoint> points;

    SpotHealItemState normalized(size_t maxStrokePoints = kSpotHealMaxPointsPerStroke) const;
    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
    static SpotHealItemState fromJson(const QJsonObject& obj, bool* ok = nullptr);

    bool operator==(const SpotHealItemState& other) const noexcept;
    bool operator!=(const SpotHealItemState& other) const noexcept { return !(*this == other); }
};

struct SpotHealStackState {
    std::vector<SpotHealItemState> items;

    bool isDefault() const noexcept { return items.empty(); }
    size_t totalStrokePoints() const noexcept;
    SpotHealStackState normalized() const;
    QJsonObject toJson() const;
    QVariantList toVariantList() const;
    static SpotHealStackState fromJson(const QJsonObject& obj);

    bool operator==(const SpotHealStackState& other) const noexcept;
    bool operator!=(const SpotHealStackState& other) const noexcept { return !(*this == other); }
};

std::vector<SpotHealPoint> decimateSpotHealStrokePoints(
    const std::vector<SpotHealPoint>& points,
    size_t maxPoints = kSpotHealMaxPointsPerStroke
);

}  // namespace rawlab
