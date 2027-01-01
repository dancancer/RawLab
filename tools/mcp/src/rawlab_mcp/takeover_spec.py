"""构建窗口接管专用的 v25 参数表：把降噪参数展开为四个桌面端单项名。"""

from __future__ import annotations

from copy import deepcopy
from typing import Any


_LEGACY_DENOISE_FIELDS = frozenset({
    "detail.denoise.raw_level",
    "detail.denoise.post_rgb",
    "detail.denoise.chroma_mode",
    "detail.denoise.wavelet",
})
_TAKEOVER_DENOISE_SUBFIELDS = ("enabled", "luma", "chroma", "coarse")


def _wire_precision_for_type(value_type: str) -> str:
    if value_type == "boolean":
        return "boolean"
    if value_type == "integer":
        return "discreteInteger"
    return "continuousDouble"


def _storage_type_for_type(value_type: str) -> str:
    if value_type == "boolean":
        return "bool"
    if value_type == "integer":
        return "int"
    return "double"


def _build_denoise_subfield_descriptor(wavelet: dict[str, Any], sub_key: str) -> dict[str, Any]:
    """从 detail.denoise.wavelet 规范推导单个窗口接管降噪字段描述符。"""
    sub_proto = (wavelet.get("protocol") or {}).get("sub_fields", {})[sub_key]
    value_type = sub_proto["value_type"]
    is_bool = value_type == "boolean"
    sub_min = None if is_bool else sub_proto.get("min")
    sub_max = None if is_bool else sub_proto.get("max")

    model_map: dict[str, Any] = {}
    for plat, model_desc in (wavelet.get("model") or {}).items():
        m_default = model_desc.get("default")
        sub_default = m_default.get(sub_key) if isinstance(m_default, dict) else None
        model_map[plat] = {
            "supported": model_desc.get("supported", False),
            "modes": list(model_desc.get("modes") or []),
            "storage_type": _storage_type_for_type(value_type),
            "nullable": model_desc.get("nullable", False),
            "min": sub_min,
            "max": sub_max,
            "default": sub_default,
            "scale_from_protocol": model_desc.get("scale_from_protocol", "p"),
            "quantization": "discrete" if is_bool or value_type == "integer" else model_desc.get("quantization", "continuous"),
        }

    ui_map: dict[str, Any] = {}
    for plat, ui_desc in (wavelet.get("ui") or {}).items():
        u_default = ui_desc.get("default")
        u_step = ui_desc.get("step")
        sub_default = u_default.get(sub_key) if isinstance(u_default, dict) else None
        sub_step = u_step.get(sub_key) if isinstance(u_step, dict) else (None if is_bool else u_step)
        ui_min = None if is_bool else (sub_min if sub_min is not None else ui_desc.get("min"))
        ui_max = None if is_bool else (sub_max if sub_max is not None else ui_desc.get("max"))
        ui_map[plat] = {
            "exposed": ui_desc.get("exposed", False),
            "modes": list(ui_desc.get("modes") or []),
            "unit": None if is_bool else ui_desc.get("unit"),
            "min": ui_min,
            "max": ui_max,
            "default": sub_default,
            "step": sub_step,
        }

    return {
        "field_id": f"detail.denoise.{sub_key}",
        "group": wavelet["group"],
        "readonly": wavelet.get("readonly", False),
        "transferable": False,
        "value_type": value_type,
        "wire_precision": _wire_precision_for_type(value_type),
        "nullable": False,
        "hdr_only": wavelet.get("hdr_only", False),
        "hdr_relative": wavelet.get("hdr_relative", False),
        "hdr_rendition": wavelet.get("hdr_rendition", False),
        "protocol": {
            "min": sub_min,
            "max": sub_max,
            "exclusive_min": False,
            "exclusive_max": False,
            "non_empty": False,
            "allowed_values": sub_proto.get("allowed_values"),
            "object_keys": None,
            "optional_keys": None,
            "sub_fields": None,
        },
        "model": model_map,
        "ui": ui_map,
    }


def build_takeover_agent_spec_v25(base_spec: dict[str, Any]) -> dict[str, Any]:
    """基于完整 v25 规范生成窗口接管参数表，替换四项旧降噪字段为四个单项。"""
    spec = deepcopy(base_spec)
    base_params = spec["parameters"]
    wavelet = base_params["detail.denoise.wavelet"]

    takeover_params: dict[str, Any] = {}
    for fid, desc in base_params.items():
        if fid == "detail.denoise.wavelet":
            for sub_key in _TAKEOVER_DENOISE_SUBFIELDS:
                sub_desc = _build_denoise_subfield_descriptor(wavelet, sub_key)
                takeover_params[sub_desc["field_id"]] = sub_desc
        elif fid in _LEGACY_DENOISE_FIELDS:
            continue
        else:
            takeover_params[fid] = desc

    total = len(takeover_params)
    transferable = sum(1 for desc in takeover_params.values() if desc.get("transferable"))
    spec["parameters"] = takeover_params
    spec["capabilities"]["total_parameters"] = total
    spec["capabilities"]["transferable_parameters"] = transferable
    spec["capabilities"]["local_only_parameters"] = total - transferable
    return spec
