"""无窗口的暗房后端：用命令行渲染单张照片，实现与窗口接管相同的 TakeoverBackend 协议。

限幅、大跳变确认和自检仍由 DarkroomAgentOrchestrator 执行，这里只保存编辑状态并取数。
照片和 RawLab 编辑记录都不会被写入；调用方从 recipe() 取走结果自行决定如何保存。
"""

from __future__ import annotations

import base64
import copy
import json
from pathlib import Path
import subprocess
import tempfile
from typing import Any
import uuid

from .adapter import CliAdapter
from .darkroom_agent import (
    DarkroomAgentOrchestrator,
    DarkroomSessionResult,
    VlmClient,
    load_agent_spec_v25,
    resolve_diff_numeric_target,
    sanitize_and_clamp_changes,
)
from .errors import AdapterError


_HSL_CHANNELS = ("red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta")
_WB = "color.white_balance."

# 字段 → (配方分组, 键, 界面值换到配方值的倍数, 配方里的中性值)。只换单位，不含任何图像计算。
_SCALARS: dict[str, tuple[str, str, float, float]] = {
    "light.exposure": ("exposure", "ev", 1.0, 0.0),
    "light.contrast": ("tone", "contrast", 0.01, 1.0),
    "light.highlights": ("tone", "highlights", -0.01, 0.0),
    "light.shadows": ("tone", "shadows", 0.01, 0.0),
    "light.s_curve": ("tone", "s_curve", 0.01, 0.0),
    "tone.black_point": ("tone", "black_point", 0.01, 0.0),
    "tone.white_point": ("tone", "white_point", 0.01, 0.0),
    "color.saturation": ("tone", "saturation", 0.01, 1.0),
    "color.vibrance": ("color", "vibrance", 0.01, 0.0),
    "effects.clarity": ("effects", "clarity", 0.01, 0.0),
    "effects.dehaze": ("effects", "dehaze", 0.01, 0.0),
    "effects.texture": ("effects", "texture", 0.01, 0.0),
}
_HSL = {f"color.hsl.{group}.{channel}": (group, index)
        for group in ("hue", "saturation", "lightness") for index, channel in enumerate(_HSL_CHANNELS)}
_WHITE_BALANCE = {_WB + "mode", _WB + "temperature_kelvin", _WB + "tint"}
SUPPORTED_FIELDS = frozenset(_SCALARS) | frozenset(_HSL) | _WHITE_BALANCE


def headless_spec(spec_v25: dict[str, Any] | None = None) -> dict[str, Any]:
    """只向模型展示无窗口后端能执行的参数，避免它提出蒙版、裁剪等做不到的调整。"""
    spec = dict(spec_v25 if spec_v25 is not None else load_agent_spec_v25())
    spec["parameters"] = {k: v for k, v in spec["parameters"].items() if k in SUPPORTED_FIELDS}
    return spec


class HeadlessTakeoverBackend:
    def __init__(
        self,
        cli: Path | str,
        photo_path: Path | str,
        *,
        scene: str = "auto",
        start_from_auto: bool = True,
        preview_edge: int = 1280,
        timeout: float = 120.0,
    ):
        self._cli = str(cli)
        self._photo = str(photo_path)
        self._preview_edge = preview_edge
        self._timeout = timeout
        self._undo: list[dict[str, Any]] = []
        self._baseline_id: str | None = None
        self.auto_adjust = self._run("auto_adjust", ["--auto-adjust", self._photo, "--scene", scene])
        self._recipe = copy.deepcopy(self.auto_adjust["recipe"])
        if not start_from_auto:
            auto = self._recipe["edits"]
            self._recipe["edits"] = {"exposure": {"mode": auto["exposure"]["mode"]}}
            # 自动调整不改降噪，这里的值就是新照片自带的默认降噪。
            if "denoise" in auto:
                self._recipe["edits"]["denoise"] = auto["denoise"]
        self._is_raw = self._recipe["input"]["type"] == "raw"

    def recipe(self, output_path: Path | str | None = None, *, format: str = "jpeg") -> dict[str, Any]:
        """当前完整配方；给出 output_path 后可直接交给命令行导出。"""
        recipe = copy.deepcopy(self._recipe)
        if output_path is not None:
            recipe["output"] = {"path": str(output_path), "format": format}
        return recipe

    def undo(self) -> bool:
        if not self._undo:
            return False
        self._recipe["edits"] = self._undo.pop()
        return True

    def capabilities(self) -> dict[str, Any]:
        return {
            "protocol_version": 1,
            "recipe_schema_version": self._recipe["schema_version"],
            "headless": True,
            "mask_stack": False,
            "supported_fields": sorted(SUPPORTED_FIELDS),
        }

    def get_state(self) -> dict[str, Any]:
        return {
            "photo_path": self._photo,
            "is_raw": self._is_raw,
            "rendition": "sdr",
            "state_ui": self._ui_state(self._recipe["edits"]),
        }

    def apply_edits(
        self,
        *,
        session_id: str | None = None,
        target_photo_path: str | None = None,
        mode: str = "diff",
        units: str = "ui",
        changes: dict[str, Any],
        mask_stack: list[dict[str, Any]] | None = None,
        confirm_large_jump: bool = False,
        provenance: dict[str, Any] | None = None,
        undo_group_label: str | None = None,
    ) -> dict[str, Any]:
        self._check_target(target_photo_path)
        edits, clamped = self._edited(changes, mode=mode, units=units, mask_stack=mask_stack)
        # 先让核心校验，非法组合不会留下半套状态。
        self._with_recipe("validate_recipe", edits, ["--print-recipe"])
        self._undo.append(self._recipe["edits"])
        self._recipe["edits"] = edits
        if self._baseline_id is None:
            self._baseline_id = f"headless-{session_id or uuid.uuid4().hex}"
        return {
            "applied": True,
            "baseline_snapshot_id": self._baseline_id,
            "undo_transaction_id": f"undo-{len(self._undo)}",
            "clamped_fields": clamped,
            "provenance": provenance,
        }

    def render_preview(
        self,
        *,
        target_photo_path: str | None = None,
        max_edge_px: int | None = None,
        format: str | None = None,
        adjustments_override: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        self._check_target(target_photo_path)
        if format not in (None, "png"):
            raise AdapterError("Headless previews are PNG only", "unsupported")
        edits = self._recipe["edits"]
        if adjustments_override:
            edits, _ = self._edited(
                adjustments_override.get("changes") or {},
                mode=str(adjustments_override.get("mode") or "diff"),
                units=str(adjustments_override.get("units") or "ui"),
                mask_stack=adjustments_override.get("mask_stack"),
            )
        with tempfile.TemporaryDirectory(prefix="rawlab-headless-") as directory:
            target = Path(directory) / "preview.png"
            result = self._with_recipe(
                "preview", edits, ["--preview", str(target), "--long-edge", str(max_edge_px or self._preview_edge)])
            data = target.read_bytes()
        return {
            "image_base64": base64.b64encode(data).decode("ascii"),
            "format": "png",
            "width": result["width"],
            "height": result["height"],
            "zero_write": True,
        }

    def get_scopes(
        self,
        *,
        target_photo_path: str | None = None,
        roi_normalized: dict[str, float] | None = None,
        include_histogram: bool = True,
        include_skin_anchor: bool = True,
    ) -> dict[str, Any]:
        self._check_target(target_photo_path)
        if roi_normalized is not None:
            raise AdapterError("Headless scopes cover the whole frame only", "unsupported")
        result = self._with_recipe(
            "analyze", self._recipe["edits"], ["--analyze", "--agent-scopes", "--long-edge", str(self._preview_edge)])
        scopes = dict(result["agent_scopes"])
        if not include_histogram:
            scopes.pop("histogram")
        if not include_skin_anchor:
            scopes.pop("skin_anchor")
        return scopes

    def _check_target(self, target: str | None) -> None:
        if target is not None and target != self._photo:
            raise AdapterError("Headless backend is bound to another photo", "invalid_argument")

    def _ui_state(self, edits: dict[str, Any]) -> dict[str, Any]:
        state: dict[str, Any] = {
            field: round((edits.get(section, {}).get(key, neutral) - neutral) / scale, 4) + 0.0
            for field, (section, key, scale, neutral) in _SCALARS.items()
        }
        hsl = edits.get("hsl", {})
        state.update({field: hsl[group][index] if group in hsl else 0.0 for field, (group, index) in _HSL.items()})
        balance = edits.get("white_balance") or {}
        mode = balance.get("mode") or ("camera" if self._is_raw else "none")
        as_shot = self.auto_adjust.get("as_shot_white_balance") or {}
        if mode == "relative":
            temperature, tint = balance["relative_temperature"], balance["relative_tint"]
        else:
            temperature = balance.get("temperature_kelvin", as_shot.get("temperature_kelvin", 6500.0))
            tint = balance.get("tint", as_shot.get("tint", 0.0))
        state.update({_WB + "mode": mode, _WB + "temperature_kelvin": temperature, _WB + "tint": tint})
        return state

    def _edited(
        self, changes: dict[str, Any], *, mode: str, units: str, mask_stack: Any,
    ) -> tuple[dict[str, Any], list[str]]:
        if units != "ui":
            raise AdapterError("Headless backend accepts units='ui' only", "unsupported")
        if mask_stack:
            raise AdapterError("Local masks are not available without an editor window", "unsupported")
        unsupported = sorted(set(changes) - SUPPORTED_FIELDS)
        if unsupported:
            raise AdapterError("Not available without an editor window: " + ", ".join(unsupported), "unsupported")
        current = self._ui_state(self._recipe["edits"])
        targets = changes
        if mode == "diff":
            # 与各桌面窗口共用同一套目标/增量判定：>=2000K 的正差值已按目标色温发来，其余按增量相加。
            targets = {
                field: resolve_diff_numeric_target(field, current[field], value)
                if isinstance(value, (int, float)) and not isinstance(value, bool)
                else value
                for field, value in changes.items()
            }
            mode = "absolute"
        _, state, clamped = sanitize_and_clamp_changes(changes=targets, mode=mode, current_ui_state=current)
        edits = copy.deepcopy(self._recipe["edits"])
        for field in changes:
            if field in _SCALARS:
                section, key, scale, neutral = _SCALARS[field]
                edits.setdefault(section, {})[key] = round(neutral + float(state[field]) * scale, 6)
            elif field in _HSL:
                group, index = _HSL[field]
                hsl = edits.setdefault("hsl", {name: [0.0] * 8 for name in ("hue", "saturation", "lightness")})
                hsl[group][index] = state[field]
        if _WHITE_BALANCE & set(changes):
            self._set_white_balance(edits, state, changes)
        return edits, clamped

    def _set_white_balance(self, edits: dict[str, Any], state: dict[str, Any], changes: dict[str, Any]) -> None:
        temperature, tint = state[_WB + "temperature_kelvin"], state[_WB + "tint"]
        numeric = changes.get(_WB + "temperature_kelvin") is not None or changes.get(_WB + "tint") is not None
        mode = changes.get(_WB + "mode")
        if mode in ("camera", "none") and not numeric:
            edits.pop("white_balance", None)
        elif temperature is None or tint is None:
            raise AdapterError("White balance needs both temperature and tint", "invalid_argument")
        elif self._is_raw:
            edits["white_balance"] = {"mode": "temperature", "temperature_kelvin": temperature, "tint": tint}
        else:
            edits["white_balance"] = {"mode": "relative", "relative_temperature": temperature, "relative_tint": tint}

    def _with_recipe(self, command: str, edits: dict[str, Any], arguments: list[str]) -> dict[str, Any]:
        with tempfile.TemporaryDirectory(prefix="rawlab-headless-") as directory:
            recipe = {**self._recipe, "edits": edits,
                      "output": {"path": str(Path(directory) / "unused.jpg"), "format": "jpeg"}}
            path = Path(directory) / "recipe.json"
            path.write_text(json.dumps(recipe, ensure_ascii=False, allow_nan=False), encoding="utf-8")
            return self._run(command, ["--recipe", str(path), *arguments])

    def _run(self, command: str, arguments: list[str]) -> dict[str, Any]:
        try:
            process = subprocess.run(
                [self._cli, *arguments, "--json"], stdin=subprocess.DEVNULL, capture_output=True, timeout=self._timeout)
        except subprocess.TimeoutExpired as exc:
            raise AdapterError("CLI task timed out", "processing_error") from exc
        except OSError as exc:
            raise AdapterError(f"Could not execute CLI: {exc}", "processing_error") from exc
        try:
            envelope = CliAdapter._parse_envelope(process.stdout, command, returncode=process.returncode)
        except AdapterError as exc:
            detail = process.stderr.decode("utf-8", errors="replace").strip()[-500:]
            raise AdapterError(f"{exc} (exit code {process.returncode}) {detail}".rstrip(), exc.code) from exc
        if not envelope.ok:
            raise AdapterError(envelope.error.message, envelope.error.code, envelope.error.status)
        return envelope.result


class _SupportedChangesOnly:
    """系统提示词面向完整编辑器，模型可能提出这里做不到的参数；去掉这些、保留其余，并记下去掉了什么。"""

    def __init__(self, client: VlmClient):
        self._client = client
        self.dropped: list[str] = []

    def next_turn(self, telemetry: dict[str, Any], step_index: int, *, convergence_requested: bool) -> dict[str, Any]:
        limits = "Only the fields listed in ui_parameters can be changed in this session; masks and all other fields are ignored."
        turn = self._client.next_turn(
            {**telemetry, "execution_limits": limits}, step_index, convergence_requested=convergence_requested)
        if not isinstance(turn, dict):
            return turn
        turn = dict(turn)
        if turn.get("action") == "apply_edits":
            asked = bool(turn.get("changes") or turn.get("mask_stack"))
            self._strip(turn)
            if asked and not turn.get("changes"):
                return {"action": "done"}
        elif isinstance(turn.get("adjustments_override"), dict):
            turn["adjustments_override"] = dict(turn["adjustments_override"])
            self._strip(turn["adjustments_override"])
        return turn

    def _strip(self, request: dict[str, Any]) -> None:
        dropped = ["mask_stack"] if request.pop("mask_stack", None) else []
        changes = request.get("changes")
        if isinstance(changes, dict):
            dropped += [field for field in changes if field not in SUPPORTED_FIELDS]
            request["changes"] = {field: value for field, value in changes.items() if field in SUPPORTED_FIELDS}
        self.dropped += [field for field in dropped if field not in self.dropped]


def run_headless_darkroom(
    *,
    cli: Path | str,
    photo_path: Path | str,
    vlm_client: VlmClient,
    intent: str,
    session_id: str,
    scene: str = "auto",
    **orchestrator_options: Any,
) -> tuple[DarkroomSessionResult, dict[str, Any]]:
    """不开窗口跑一次暗房助手，返回会话结果和最终配方。

    照片打不开（文件不存在、HDR 图像、命令行不可用）时抛 AdapterError；会话开始后的失败写在结果里。
    被忽略的参数列在 result.clamped_or_scrubbed_fields。
    """
    backend = HeadlessTakeoverBackend(cli, photo_path, scene=scene)
    client = _SupportedChangesOnly(vlm_client)
    orchestrator = DarkroomAgentOrchestrator(
        vlm_client=client, backend=backend, spec_v25=headless_spec(), **orchestrator_options)
    result = orchestrator.run(intent=intent, session_id=session_id)
    result.clamped_or_scrubbed_fields += [f for f in client.dropped if f not in result.clamped_or_scrubbed_fields]
    # 白平衡模式会随色温一起变，以实际渲染所用的状态为准
    result.final_ui_state = backend.get_state()["state_ui"]
    return result, backend.recipe()
