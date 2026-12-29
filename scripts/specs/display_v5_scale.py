"""Helpers for emitting display_v5_relative_scale constants from adjustment-fields-v1.json."""

from __future__ import annotations

from typing import Any


def get_scale(doc: dict[str, Any]) -> dict[str, Any]:
    return next(f for f in doc["fields"] if f["field_id"] == "color.white_balance.temperature_kelvin")[
        "display_v5_relative_scale"
    ]


def swift_lines(doc: dict[str, Any], fmt: Any) -> list[str]:
    ds = get_scale(doc)
    return [
        "        public enum DisplayV5RelativeWb {",
        f"            public static let zeroKelvin: Double = {fmt(ds['zero_kelvin'])}",
        f"            public static let miredPerUnit: Double = {fmt(ds['mired_per_unit'])}",
        f"            public static let sliderMin: Double = {fmt(ds['min_slider'])}",
        f"            public static let sliderMax: Double = {fmt(ds['max_slider'])}",
        f"            public static let sliderRange: ClosedRange<Double> = {fmt(ds['min_slider'])}...{fmt(ds['max_slider'])}",
        "        }",
    ]


def kotlin_lines(doc: dict[str, Any], fmt: Any) -> list[str]:
    ds = get_scale(doc)
    return [
        "        object DisplayV5RelativeWb { "
        f"const val zeroKelvin = {fmt(ds['zero_kelvin'])}; "
        f"const val miredPerUnit = {fmt(ds['mired_per_unit'])}; "
        f"const val sliderMin = {fmt(ds['min_slider'])}; "
        f"const val sliderMax = {fmt(ds['max_slider'])} }}",
    ]


def csharp_lines(doc: dict[str, Any], fmt: Any) -> list[str]:
    ds = get_scale(doc)
    return [
        "        public static class DisplayV5RelativeWb",
        "        {",
        f"            public const double ZeroKelvin = {fmt(ds['zero_kelvin'])};",
        f"            public const double MiredPerUnit = {fmt(ds['mired_per_unit'])};",
        f"            public const double SliderMin = {fmt(ds['min_slider'])};",
        f"            public const double SliderMax = {fmt(ds['max_slider'])};",
        "        }",
    ]


def cpp_core_lines(doc: dict[str, Any], fmt: Any) -> list[str]:
    ds = get_scale(doc)
    return [
        "namespace DisplayV5RelativeWb {",
        f"inline constexpr double kZeroKelvin = {fmt(ds['zero_kelvin'])};",
        f"inline constexpr double kMiredPerUnit = {fmt(ds['mired_per_unit'])};",
        f"inline constexpr double kSliderMin = {fmt(ds['min_slider'])};",
        f"inline constexpr double kSliderMax = {fmt(ds['max_slider'])};",
        "} // namespace DisplayV5RelativeWb",
        "",
    ]


def linux_cpp_line(doc: dict[str, Any], fmt: Any) -> str:
    ds = get_scale(doc)
    return (
        "namespace DisplayV5RelativeWb {\n"
        f"    inline constexpr double kZeroKelvin = {fmt(ds['zero_kelvin'])}, "
        f"kMiredPerUnit = {fmt(ds['mired_per_unit'])}, "
        f"kSliderMin = {fmt(ds['min_slider'])}, "
        f"kSliderMax = {fmt(ds['max_slider'])};\n"
        "}"
    )


def attach_mcp_metadata(entry: dict[str, Any], target: dict[str, Any]) -> None:
    ds = entry.get("display_v5_relative_scale")
    if not ds:
        return
    target["display_v5_relative_scale"] = ds
    target["display_v5_relative_note"] = (
        "Protocol always uses Kelvin. For non-RAW SDR images at processing version >= 5, "
        f"the UI slider is {int(ds['min_slider'])}..{int(ds['max_slider'])} mapped via "
        f"u = (1e6/{int(ds['zero_kelvin'])} - 1e6/K) / {ds['mired_per_unit']} and "
        f"K = 1e6 / (1e6/{int(ds['zero_kelvin'])} - {ds['mired_per_unit']}*u) "
        f"(u = 0 -> {int(ds['zero_kelvin'])} K); UI tint range is "
        f"{int(ds['min_slider'])}..{int(ds['max_slider'])}."
    )
