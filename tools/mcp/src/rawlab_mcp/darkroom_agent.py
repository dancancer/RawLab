"""#784 Natural-Language Darkroom Agent orchestrator with BYOK/offline VLM adapters and 4-fold guardrails."""

from __future__ import annotations

import asyncio
from dataclasses import dataclass, field
import json
import math
import os
from pathlib import Path
import re
import sys
import time
from typing import Any, Callable, Literal, Protocol
import urllib.error
import urllib.parse
import urllib.request

from .adapter import load_agent_spec_v25
from .darkroom_skill import build_darkroom_system_prompt, enrich_telemetry_with_skill, is_reasoning_openai_model, is_text_only_image_rejection, normalize_openai_chat_url, resolve_diff_numeric_target, settle_image_masks, strip_thinking_blocks, without_raster_data
from .errors import AdapterError
from .ipc_client import IpcClientError, IpcTakeoverClient


BUNDLED_AGENT_POLICY_PATH = Path(__file__).resolve().with_name("agent_policy.json")


def load_agent_policy() -> dict[str, Any]:
    """Load canonical Darkroom Assistant policy constants generated from Shared/specs/agent-policy-v1.json."""
    return json.loads(BUNDLED_AGENT_POLICY_PATH.read_text(encoding="utf-8"))


_AGENT_POLICY = load_agent_policy()
_CONVERGENCE_POLICY = _AGENT_POLICY["convergence_policy"]
_CONVERGENCE_TRIGGERS = _CONVERGENCE_POLICY["triggers"]

MAX_REGION_ANCHORS = 4
PROBE_RADIUS_NORM = float(_AGENT_POLICY["probe_radius_norm"])
NOMINAL_MAX_PLAN_STEPS = int(_CONVERGENCE_POLICY["nominal_max_plan_steps"])
MAX_AUTO_CONVERGENCE_STEPS = int(_CONVERGENCE_POLICY["max_auto_convergence_steps"])
JUMP_CONFIRM_EXPOSURE_EV = 2.0
JUMP_CONFIRM_SHADOWS = 55.0
CONVERGENCE_HIGHLIGHT_CLIP_PCT_GT = float(_CONVERGENCE_TRIGGERS["highlight_clip_pct_gt"])
CONVERGENCE_OVERSAT_PCT_GT = float(_CONVERGENCE_TRIGGERS["oversat_pct_gt"])
VALID_SOURCE_KINDS = frozenset({"user", "agent_mcp", "agent_cli", "agent_assistant"})
LOOPBACK_HOSTS = frozenset({"127.0.0.1", "localhost", "::1"})

_SECRET_PATTERNS = (
    re.compile(r"(?i)(authorization\s*[:=]\s*bearer\s+)[^\s\"']+"),
    re.compile(r"(?i)(x-api-key\s*[:=]\s*)[^\s\"']+"),
    re.compile(r"(?i)(x-goog-api-key\s*[:=]\s*)[^\s\"']+"),
    re.compile(r"\bsk-[A-Za-z0-9_-]{8,}\b"),
    re.compile(r"\bAIza[A-Za-z0-9_-]{12,}\b"),
)


def redact_secrets(text: str, extra_secrets: tuple[str, ...] = ()) -> str:
    """Redact API keys and auth tokens from logs, errors, and trace strings."""
    if not text:
        return text
    out = text
    for secret in extra_secrets:
        if secret and len(secret) >= 4:
            out = out.replace(secret, "[REDACTED]")
    for pat in _SECRET_PATTERNS:
        if pat.groups >= 1:
            out = pat.sub(r"\1[REDACTED]", out)
        else:
            out = pat.sub("[REDACTED]", out)
    return out


def _is_loopback_url(url: str) -> bool:
    parsed = urllib.parse.urlparse(url)
    if parsed.scheme not in ("http", "https"):
        return False
    host = (parsed.hostname or "").lower()
    return host in LOOPBACK_HOSTS


@dataclass(frozen=True)
class VlmProviderConfig:
    provider: Literal["openai_compatible", "local_vlm", "anthropic", "gemini", "mock"] = "local_vlm"
    endpoint: str = "http://127.0.0.1:11434/v1/chat/completions"
    model: str = "qwen2.5-vl:7b"
    api_key: str | None = None
    offline_only: bool = True
    upload_consent_granted: bool = False
    timeout_s: float = 60.0

    def validate(self) -> None:
        if self.provider not in ("openai_compatible", "local_vlm", "anthropic", "gemini", "mock"):
            raise AdapterError(f"Unsupported VLM provider: {self.provider}", "unsupported")
        if not math.isfinite(self.timeout_s) or self.timeout_s <= 0:
            raise AdapterError("VLM timeout_s must be finite and positive", "invalid_argument")
        if self.provider == "mock":
            return
        if self.provider == "local_vlm":
            if not _is_loopback_url(self.endpoint):
                raise AdapterError(
                    "local_vlm endpoint must target a loopback address (127.0.0.1, localhost, or ::1)",
                    "permission_denied",
                )
            return
        if self.offline_only:
            raise AdapterError(
                f"Cloud VLM provider '{self.provider}' is blocked when offline_only=True",
                "permission_denied",
            )
        if not self.upload_consent_granted:
            raise AdapterError(
                "First-upload consent is required before sending photo telemetry to a cloud VLM",
                "permission_denied",
            )
        if not (self.api_key and self.api_key.strip()):
            raise AdapterError(
                f"BYOK api_key is required for cloud provider '{self.provider}'",
                "invalid_argument",
            )
        parsed = urllib.parse.urlparse(self.endpoint)
        if parsed.scheme != "https" or not parsed.hostname:
            raise AdapterError("Cloud VLM endpoint must use HTTPS", "invalid_argument")


class VlmClient(Protocol):
    def next_turn(self, telemetry: dict[str, Any], step_index: int, *, convergence_requested: bool) -> dict[str, Any]:
        """Return a structured Darkroom turn dict (render_preview, apply_edits, or done)."""


def _extract_json_object(raw_text: str) -> dict[str, Any]:
    text = strip_thinking_blocks(raw_text)
    if text.startswith("```"):
        lines = text.splitlines()
        if lines and lines[0].startswith("```"):
            lines = lines[1:]
        if lines and lines[-1].strip() == "```":
            lines = lines[:-1]
        text = "\n".join(lines).strip()
    try:
        parsed = json.loads(text)
    except ValueError:
        start = text.find("{")
        end = text.rfind("}")
        if start == -1 or end == -1 or end <= start:
            raise AdapterError("VLM response did not contain a valid JSON object", "processing_error")
        parsed = json.loads(text[start : end + 1])
    if not isinstance(parsed, dict):
        raise AdapterError("VLM JSON response must be an object", "processing_error")
    return parsed


def _http_post_json(
    url: str,
    headers: dict[str, str],
    body: dict[str, Any],
    timeout_s: float,
    *,
    secrets: tuple[str, ...] = (),
) -> dict[str, Any]:
    encoded = json.dumps(body, ensure_ascii=False, allow_nan=False).encode("utf-8")
    req = urllib.request.Request(url, data=encoded, headers=headers, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout_s) as resp:
            raw = resp.read().decode("utf-8", errors="replace")
    except urllib.error.HTTPError as exc:
        err_body = exc.read().decode("utf-8", errors="replace") if exc.fp else str(exc)
        raise AdapterError(
            redact_secrets(f"VLM HTTP {exc.code}: {err_body}", secrets),
            "processing_error",
        ) from exc
    except urllib.error.URLError as exc:
        raise AdapterError(
            redact_secrets(f"VLM request failed: {exc.reason}", secrets),
            "processing_error",
        ) from exc
    try:
        data = json.loads(raw)
    except ValueError as exc:
        raise AdapterError(redact_secrets(f"VLM returned invalid JSON: {exc}", secrets), "processing_error") from exc
    if not isinstance(data, dict):
        raise AdapterError("VLM HTTP response must be a JSON object", "processing_error")
    return data


class HttpVlmClient:
    """Vision LLM adapter supporting OpenAI-compatible (cloud & localhost), Anthropic, and Gemini APIs."""

    def __init__(self, config: VlmProviderConfig, *, skill_profile: str = "auto", custom_skill_markdown: str | None = None):
        config.validate()
        self.config = config
        self.skill_profile = skill_profile
        self.custom_skill_markdown = custom_skill_markdown
        self._secrets = (config.api_key,) if config.api_key else ()

    def _build_system_prompt(self, telemetry: dict[str, Any] | None = None, *, convergence_requested: bool = False) -> str:
        t = telemetry or {}
        return build_darkroom_system_prompt(requested_profile=self.skill_profile or t.get("skill_profile"), intent=t.get("intent"), region_anchors=t.get("region_anchors"), custom_skill_markdown=self.custom_skill_markdown, convergence_requested=convergence_requested)

    def next_turn(self, telemetry: dict[str, Any], step_index: int, *, convergence_requested: bool) -> dict[str, Any]:
        self.config.validate()
        prompt_payload = {
            "step": step_index,
            "convergence_requested": convergence_requested,
            "telemetry": {k: v for k, v in telemetry.items() if k != "preview_image_base64"},
        }
        user_text = json.dumps(prompt_payload, ensure_ascii=False, allow_nan=False)
        image_b64 = telemetry.get("preview_image_base64")
        mime = telemetry.get("preview_mime_type") or "image/jpeg"

        if self.config.provider in ("openai_compatible", "local_vlm"):
            headers = {"Content-Type": "application/json"}
            if self.config.api_key:
                headers["Authorization"] = f"Bearer {self.config.api_key}"
            url = normalize_openai_chat_url(self.config.endpoint)
            has_img = isinstance(image_b64, str) and bool(image_b64)
            sys_prompt = self._build_system_prompt(telemetry, convergence_requested=convergence_requested)
            user_content: Any = [{"type": "text", "text": user_text}, {"type": "image_url", "image_url": {"url": f"data:{mime};base64,{image_b64}"}}] if has_img else user_text
            body: dict[str, Any] = {"model": self.config.model, "messages": [{"role": "system", "content": sys_prompt}, {"role": "user", "content": user_content}]}
            if not is_reasoning_openai_model(self.config.model):
                body["temperature"] = 0.1
            try:
                resp = _http_post_json(url, headers, body, self.config.timeout_s, secrets=self._secrets)
            except AdapterError as exc:
                if not (has_img and is_text_only_image_rejection(str(exc))):
                    raise
                body["messages"][1]["content"] = user_text
                resp = _http_post_json(url, headers, body, self.config.timeout_s, secrets=self._secrets)
            choices = resp.get("choices") or []
            if not choices or not isinstance(choices[0], dict):
                raise AdapterError("OpenAI-compatible VLM response missing choices", "processing_error")
            return _extract_json_object(str((choices[0].get("message") or {}).get("content", "")))

        if self.config.provider == "anthropic":
            user_blocks: list[dict[str, Any]] = []
            if isinstance(image_b64, str) and image_b64:
                user_blocks.append({
                    "type": "image",
                    "source": {"type": "base64", "media_type": mime, "data": image_b64},
                })
            user_blocks.append({"type": "text", "text": user_text})
            headers = {
                "Content-Type": "application/json",
                "x-api-key": self.config.api_key or "",
                "anthropic-version": "2023-06-01",
            }
            body = {
                "model": self.config.model,
                "max_tokens": 1024,
                "system": self._build_system_prompt(telemetry, convergence_requested=convergence_requested),
                "messages": [{"role": "user", "content": user_blocks}],
            }
            resp = _http_post_json(self.config.endpoint, headers, body, self.config.timeout_s, secrets=self._secrets)
            blocks = resp.get("content") or []
            text_parts = [str(b.get("text", "")) for b in blocks if isinstance(b, dict) and b.get("type") == "text"]
            return _extract_json_object("\n".join(text_parts))

        if self.config.provider == "gemini":
            parts: list[dict[str, Any]] = [{"text": self._build_system_prompt(telemetry, convergence_requested=convergence_requested) + "\n" + user_text}]
            if isinstance(image_b64, str) and image_b64:
                parts.append({"inlineData": {"mimeType": mime, "data": image_b64}})
            url = self.config.endpoint.format(model=self.config.model)
            headers = {
                "Content-Type": "application/json",
                "x-goog-api-key": self.config.api_key or "",
            }
            body = {
                "contents": [{"role": "user", "parts": parts}],
                "generationConfig": {"temperature": 0.1},
            }
            resp = _http_post_json(url, headers, body, self.config.timeout_s, secrets=self._secrets)
            candidates = resp.get("candidates") or []
            if not candidates or not isinstance(candidates[0], dict):
                raise AdapterError("Gemini VLM response missing candidates", "processing_error")
            c_parts = ((candidates[0].get("content") or {}).get("parts")) or []
            text_parts = [str(p.get("text", "")) for p in c_parts if isinstance(p, dict) and "text" in p]
            return _extract_json_object("\n".join(text_parts))

        raise AdapterError(f"Unsupported VLM provider: {self.config.provider}", "unsupported")


@dataclass(frozen=True)
class RegionAnchor:
    x: float
    y: float
    label: str = "anchor"
    hsb: dict[str, float] | None = None
    portrait_skin_check: dict[str, Any] | None = None

    def as_dict(self) -> dict[str, Any]:
        if not (isinstance(self.x, (int, float)) and isinstance(self.y, (int, float))):
            raise AdapterError("Anchor coordinates must be numeric", "invalid_argument")
        if not (math.isfinite(self.x) and math.isfinite(self.y)):
            raise AdapterError("Anchor coordinates must be finite", "invalid_argument")
        if not (0.0 <= float(self.x) <= 1.0 and 0.0 <= float(self.y) <= 1.0):
            raise AdapterError("Anchor coordinates must lie in [0.0, 1.0]", "invalid_argument")
        out: dict[str, Any] = {
            "x": round(float(self.x), 6),
            "y": round(float(self.y), 6),
            "label": self.label or "anchor",
        }
        if self.hsb is not None:
            out["hsb"] = self.hsb
        if self.portrait_skin_check is not None:
            out["portrait_skin_check"] = self.portrait_skin_check
        return out


def pack_darkroom_telemetry(
    *,
    intent: str,
    photo_path: str,
    is_raw: bool = True,
    rendition: str = "sdr",
    current_ui_state: dict[str, Any] | None = None,
    scopes: dict[str, Any] | None = None,
    bsh_diagnostics: dict[str, Any] | None = None,
    region_anchors: list[RegionAnchor | dict[str, Any]] | None = None,
    preview_image_base64: str | None = None,
    preview_mime_type: str = "image/jpeg",
    spec_v25: dict[str, Any] | None = None,
    skill_profile: str = "auto",
) -> dict[str, Any]:
    """Pack B->S->H full-image + up to 4 region anchor telemetry + UI-unit parameter descriptors."""
    anchors_in = list(region_anchors or [])
    if len(anchors_in) > MAX_REGION_ANCHORS:
        raise AdapterError(f"At most {MAX_REGION_ANCHORS} region anchors are allowed", "invalid_argument")
    packed_anchors: list[dict[str, Any]] = []
    for item in anchors_in:
        if isinstance(item, RegionAnchor):
            packed_anchors.append(item.as_dict())
        elif isinstance(item, dict):
            packed_anchors.append(
                RegionAnchor(
                    x=item["x"],
                    y=item["y"],
                    label=str(item.get("label") or "anchor"),
                    hsb=item.get("hsb"),
                    portrait_skin_check=item.get("portrait_skin_check"),
                ).as_dict()
            )
        else:
            raise AdapterError("Region anchor must be a RegionAnchor or dict", "invalid_argument")

    spec = spec_v25 if spec_v25 is not None else load_agent_spec_v25()
    ui_descriptors = {
        fid: {
            "group": desc.get("group"),
            "value_type": desc.get("value_type"),
            "ui": ui_spec,
        }
        for fid, desc in spec["parameters"].items()
        if (ui_spec := _ui_spec_for_platform(desc)).get("exposed")
    }
    packed: dict[str, Any] = {
        "protocol": "agent-darkroom-v1",
        "intent": intent,
        "photo": {
            "photo_path": photo_path,
            "is_raw": bool(is_raw),
            "rendition": rendition,
        },
        "current_ui_state": without_raster_data(current_ui_state or {}),
        "scopes": dict(scopes or {}),
        "bsh_diagnostics": dict(bsh_diagnostics or {}),
        "region_anchors": packed_anchors,
        "ui_parameters": ui_descriptors,
    }
    if preview_image_base64:
        packed["preview_image_base64"] = preview_image_base64
        packed["preview_mime_type"] = preview_mime_type
    return enrich_telemetry_with_skill(packed, requested_profile=skill_profile, intent=intent, region_anchors=packed_anchors)


def _ui_spec_for_platform(desc: dict[str, Any], platform: str | None = None) -> dict[str, Any]:
    plat = platform or ("windows" if os.name == "nt" else ("linux" if sys.platform.startswith("linux") else "macos"))
    ui = desc.get("ui") or {}
    if plat in ui:
        entry = ui[plat]
        return entry if isinstance(entry, dict) else {}
    if plat == "linux":
        fallback = ui.get("macos")
        return fallback if isinstance(fallback, dict) else {}
    return {}


def _ui_bounds(
    desc: dict[str, Any],
    *,
    rendition: str = "sdr",
    platform: str | None = None,
) -> tuple[float | None, float | None]:
    ui_spec = _ui_spec_for_platform(desc, platform)
    proto = desc.get("protocol") or {}
    if rendition == "hdr" and ui_spec.get("hdr_min") is not None and ui_spec.get("hdr_max") is not None:
        return float(ui_spec["hdr_min"]), float(ui_spec["hdr_max"])
    lo = ui_spec.get("min")
    hi = ui_spec.get("max")
    if lo is None and hi is None:
        lo = proto.get("min")
        hi = proto.get("max")
    return (float(lo) if lo is not None else None), (float(hi) if hi is not None else None)


def _is_non_finite_input(value: Any) -> bool:
    if isinstance(value, str):
        return value.strip().lower() in {"nan", "inf", "+inf", "-inf", "infinity", "+infinity", "-infinity"}
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        return not math.isfinite(float(value))
    return False


def sanitize_and_clamp_changes(
    *,
    changes: dict[str, Any],
    mode: str,
    current_ui_state: dict[str, Any],
    spec_v25: dict[str, Any] | None = None,
    rendition: str = "sdr",
    platform: str | None = None,
) -> tuple[dict[str, Any], dict[str, Any], list[str]]:
    """
    Fold 1 Guardrail: Reject/scrub NaN/Inf and clamp finite numeric values to spec bounds.

    Returns (sanitized_changes_for_wire, updated_ui_state, clamped_or_scrubbed_fields).
    """
    if mode not in ("diff", "absolute"):
        raise AdapterError(f"Unsupported edit mode: {mode}", "invalid_argument")
    if not isinstance(changes, dict):
        raise AdapterError("changes must be a JSON object", "invalid_argument")

    spec = spec_v25 if spec_v25 is not None else load_agent_spec_v25()
    params = spec["parameters"]
    next_state = dict(current_ui_state)
    sanitized: dict[str, Any] = {}
    clamped_or_scrubbed: list[str] = []

    for fid, raw_val in changes.items():
        if fid not in params:
            raise AdapterError(f"Unknown v25 parameter field_id: {fid}", "invalid_argument")
        desc = params[fid]
        vtype = desc.get("value_type")

        if _is_non_finite_input(raw_val):
            clamped_or_scrubbed.append(fid)
            continue

        if raw_val is None:
            if not desc.get("nullable", False):
                raise AdapterError(f"Field '{fid}' is not nullable", "invalid_argument")
            sanitized[fid] = None
            next_state[fid] = None
            continue

        if vtype in ("number", "integer"):
            if isinstance(raw_val, bool) or not isinstance(raw_val, (int, float)):
                raise AdapterError(f"Field '{fid}' must be numeric", "invalid_argument")
            val = float(raw_val)
            lo, hi = _ui_bounds(desc, rendition=rendition, platform=platform)
            cur_raw = next_state.get(fid, _ui_spec_for_platform(desc, platform).get("default", 0.0))
            cur = float(cur_raw) if isinstance(cur_raw, (int, float)) and not isinstance(cur_raw, bool) else 0.0
            target = resolve_diff_numeric_target(fid, cur, val) if mode == "diff" else val
            if fid == "geometry.quarter_turns":
                target = float(round(target) % 4)  # A turn goes round: one more after 3 is 0, one less than 0 is 3.
            was_clamped = False
            if lo is not None and target < lo:
                target = lo
                was_clamped = True
            elif hi is not None and target > hi:
                target = hi
                was_clamped = True
            if vtype == "integer":
                target = float(int(round(target)))
            target = round(target, 6)
            if was_clamped:
                clamped_or_scrubbed.append(fid)
            next_state[fid] = int(target) if vtype == "integer" else target
            if mode == "diff":
                sanitized[fid] = round(target - cur, 6)
            else:
                sanitized[fid] = int(target) if vtype == "integer" else target
        elif vtype == "boolean":
            if type(raw_val) is not bool:
                raise AdapterError(f"Field '{fid}' must be a boolean", "invalid_argument")
            sanitized[fid] = raw_val
            next_state[fid] = raw_val
        elif vtype == "string":
            if not isinstance(raw_val, str):
                raise AdapterError(f"Field '{fid}' must be a string", "invalid_argument")
            allowed = (desc.get("protocol") or {}).get("allowed_values")
            if allowed is not None and raw_val not in allowed:
                raise AdapterError(f"Field '{fid}' value '{raw_val}' not in allowed_values", "invalid_argument")
            sanitized[fid] = raw_val
            next_state[fid] = raw_val
        elif vtype == "object":
            if not isinstance(raw_val, dict):
                raise AdapterError(f"Field '{fid}' must be a JSON object", "invalid_argument")
            sanitized[fid] = raw_val
            next_state[fid] = raw_val
        else:
            sanitized[fid] = raw_val
            next_state[fid] = raw_val

    return sanitized, next_state, clamped_or_scrubbed


def check_large_jump(
    *,
    sanitized_changes: dict[str, Any],
    mode: str,
    current_ui_state: dict[str, Any],
    confirm_large_jump: bool = False,
    confirm_callback: Callable[[float, float, dict[str, Any]], bool] | None = None,
) -> None:
    """Fold 2 Guardrail: Enforce confirmation when |ΔEV| > 2.0 or |Δshadows| > 55.0."""
    delta_ev = 0.0
    if "light.exposure" in sanitized_changes and sanitized_changes["light.exposure"] is not None:
        val = float(sanitized_changes["light.exposure"])
        if mode == "diff":
            delta_ev = abs(val)
        else:
            cur = float(current_ui_state.get("light.exposure") or 0.0)
            delta_ev = abs(val - cur)

    delta_sh = 0.0
    if "light.shadows" in sanitized_changes and sanitized_changes["light.shadows"] is not None:
        val = float(sanitized_changes["light.shadows"])
        if mode == "diff":
            delta_sh = abs(val)
        else:
            cur = float(current_ui_state.get("light.shadows") or 0.0)
            delta_sh = abs(val - cur)

    if (delta_ev > JUMP_CONFIRM_EXPOSURE_EV or delta_sh > JUMP_CONFIRM_SHADOWS) and not confirm_large_jump:
        if confirm_callback is not None:
            approved = bool(confirm_callback(delta_ev, delta_sh, sanitized_changes))
            if approved:
                return
            raise IpcClientError(
                "User declined large adjustment jump",
                "user_declined_jump",
                rpc_code=-32014,
                data={"reason": "user_declined_jump", "abs_delta_exposure_ev": delta_ev, "abs_delta_shadows": delta_sh},
            )
        raise IpcClientError(
            "Large adjustment jump requires explicit confirmation (|ΔEV| > 2.0 or |Δshadows| > 55)",
            "jump_confirmation_required",
            rpc_code=-32013,
            data={
                "reason": "jump_confirmation_required",
                "abs_delta_exposure_ev": delta_ev,
                "abs_delta_shadows": delta_sh,
            },
        )


def needs_auto_convergence(scopes: dict[str, Any] | None) -> tuple[bool, list[str]]:
    """Evaluate bounded self-inspection triggers loaded from bundled agent_policy.json."""
    if not isinstance(scopes, dict) or not scopes:
        return False, []
    reasons: list[str] = []
    hi = scopes.get("highlight_clip_pct")
    if isinstance(hi, (int, float)) and not isinstance(hi, bool) and float(hi) > CONVERGENCE_HIGHLIGHT_CLIP_PCT_GT:
        reasons.append(f"highlight_clip_pct > {CONVERGENCE_HIGHLIGHT_CLIP_PCT_GT}")
    sat = scopes.get("oversat_pct")
    if isinstance(sat, (int, float)) and not isinstance(sat, bool) and float(sat) > CONVERGENCE_OVERSAT_PCT_GT:
        reasons.append(f"oversat_pct > {CONVERGENCE_OVERSAT_PCT_GT}")
    skin = scopes.get("skin_anchor")
    if isinstance(skin, dict) and skin.get("detected") is True and skin.get("in_target_window") is False:
        reasons.append("skin_anchor_out_of_window")
    return bool(reasons), reasons


def _validate_provenance(prov: dict[str, Any] | None, *, default_note: str = "") -> dict[str, Any]:
    raw = dict(prov or {})
    source_kind = raw.get("source_kind", "agent_assistant")
    if source_kind not in VALID_SOURCE_KINDS:
        raise AdapterError("Invalid provenance source_kind", "invalid_argument")
    note = raw.get("source_note", default_note)
    if not isinstance(note, str) or "\x00" in note:
        raise AdapterError("provenance.source_note must be valid UTF-8 without NUL bytes", "invalid_argument")
    if len(note) > 512:
        raise AdapterError("provenance.source_note must not exceed 512 Unicode characters", "invalid_argument")
    ts = raw.get("source_timestamp_ms")
    if ts is None:
        ts = int(time.time() * 1000)
    elif type(ts) is not int or ts < 0:
        raise AdapterError("provenance.source_timestamp_ms must be a non-negative integer", "invalid_argument")
    return {"source_kind": source_kind, "source_note": note, "source_timestamp_ms": ts}


class TakeoverBackend(Protocol):
    """Backend transport abstraction implemented by IpcTakeoverClient or local replay harness."""

    def capabilities(self) -> dict[str, Any]: ...
    def get_state(self) -> dict[str, Any]: ...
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
    ) -> dict[str, Any]: ...
    def render_preview(
        self,
        *,
        target_photo_path: str | None = None,
        max_edge_px: int | None = None,
        format: str | None = None,
        adjustments_override: dict[str, Any] | None = None,
    ) -> dict[str, Any]: ...
    def get_scopes(
        self,
        *,
        target_photo_path: str | None = None,
        roi_normalized: dict[str, float] | None = None,
        include_histogram: bool = True,
        include_skin_anchor: bool = True,
    ) -> dict[str, Any]: ...


@dataclass
class DarkroomSessionResult:
    ok: bool
    session_id: str
    photo_path: str
    baseline_snapshot_id: str | None = None
    baseline_snapshot_count: int = 0
    plan_steps_executed: int = 0
    convergence_steps_executed: int = 0
    zero_write_previews_executed: int = 0
    undo_steps_to_initial: int = 0
    undo_reverts_mask_stack_v1: bool = False
    clamped_or_scrubbed_fields: list[str] = field(default_factory=list)
    final_ui_state: dict[str, Any] = field(default_factory=dict)
    final_scopes: dict[str, Any] = field(default_factory=dict)
    final_source_kind: str | None = None
    final_mask_stack: list[dict[str, Any]] | None = None
    turns: list[dict[str, Any]] = field(default_factory=list)
    error_code: str | None = None
    error_message: str | None = None

    def as_dict(self) -> dict[str, Any]:
        return {
            "ok": self.ok,
            "session_id": self.session_id,
            "photo_path": self.photo_path,
            "baseline_snapshot_id": self.baseline_snapshot_id,
            "baseline_snapshot_count": self.baseline_snapshot_count,
            "plan_steps_executed": self.plan_steps_executed,
            "convergence_steps_executed": self.convergence_steps_executed,
            "zero_write_previews_executed": self.zero_write_previews_executed,
            "undo_steps_to_initial": self.undo_steps_to_initial,
            "undo_reverts_mask_stack_v1": self.undo_reverts_mask_stack_v1,
            "clamped_or_scrubbed_fields": list(self.clamped_or_scrubbed_fields),
            "final_ui_state": without_raster_data(self.final_ui_state),
            "final_scopes": dict(self.final_scopes),
            "final_source_kind": self.final_source_kind,
            "final_mask_stack": without_raster_data(self.final_mask_stack),
            "turns": list(self.turns),
            "error_code": self.error_code,
            "error_message": self.error_message,
        }


class DarkroomAgentOrchestrator:
    """Bounded #784 Darkroom orchestrator enforcing 4-fold guardrails and max-1 convergence."""

    def __init__(
        self,
        *,
        vlm_client: VlmClient,
        backend: TakeoverBackend,
        spec_v25: dict[str, Any] | None = None,
        max_plan_steps: int = NOMINAL_MAX_PLAN_STEPS,
        max_convergence_steps: int = MAX_AUTO_CONVERGENCE_STEPS,
        confirm_callback: Callable[[float, float, dict[str, Any]], bool] | None = None,
        cancel_check: Callable[[], bool] | None = None,
        secrets_to_redact: tuple[str, ...] = (),
    ):
        if not 1 <= max_plan_steps <= NOMINAL_MAX_PLAN_STEPS:
            raise AdapterError(f"max_plan_steps must be in 1..{NOMINAL_MAX_PLAN_STEPS}", "invalid_argument")
        if not 0 <= max_convergence_steps <= MAX_AUTO_CONVERGENCE_STEPS:
            raise AdapterError(f"max_convergence_steps must be in 0..{MAX_AUTO_CONVERGENCE_STEPS}", "invalid_argument")
        self.vlm_client = vlm_client
        self.backend = backend
        self.spec_v25 = spec_v25 if spec_v25 is not None else load_agent_spec_v25()
        self.max_plan_steps = max_plan_steps
        self.max_convergence_steps = max_convergence_steps
        self.confirm_callback = confirm_callback
        self.cancel_check = cancel_check
        self._secrets = secrets_to_redact

    def _check_cancelled(self) -> None:
        if self.cancel_check is not None and self.cancel_check():
            raise IpcClientError(
                "Agent takeover cancelled or revoked by user",
                "user_revoked",
                rpc_code=-32010,
                data={"reason": "user_revoked"},
            )

    def run(
        self,
        *,
        intent: str,
        session_id: str,
        region_anchors: list[RegionAnchor | dict[str, Any]] | None = None,
        bsh_diagnostics: dict[str, Any] | None = None,
        confirm_large_jump: bool = False,
        skill_profile: str = "auto",
    ) -> DarkroomSessionResult:
        if not intent or not isinstance(intent, str):
            raise AdapterError("intent must be a nonempty string", "invalid_argument")
        if not session_id or not isinstance(session_id, str):
            raise AdapterError("session_id must be a nonempty string", "invalid_argument")

        result = DarkroomSessionResult(
            ok=True,
            session_id=session_id,
            photo_path="",
        )

        last_preview_b64: str | None = None
        last_preview_mime = "image/jpeg"
        convergence_needed = False
        convergence_reasons: list[str] = []

        try:
            self._check_cancelled()
            state_resp = self.backend.get_state()
            photo_path = str(state_resp.get("photo_path") or "")
            is_raw = bool(state_resp.get("is_raw", True))
            rendition = str(state_resp.get("rendition") or "sdr")
            current_ui = dict(state_resp.get("state_ui") or {})
            scopes = self.backend.get_scopes(target_photo_path=photo_path or None)
            result.photo_path = photo_path
            result.final_ui_state = dict(current_ui)
            result.final_scopes = dict(scopes)
            for step_idx in range(1, self.max_plan_steps + self.max_convergence_steps + 1):
                self._check_cancelled()

                if not convergence_needed and result.plan_steps_executed >= self.max_plan_steps:
                    break
                if convergence_needed and result.convergence_steps_executed >= self.max_convergence_steps:
                    break

                telemetry = pack_darkroom_telemetry(
                    intent=intent,
                    photo_path=photo_path,
                    is_raw=is_raw,
                    rendition=rendition,
                    current_ui_state=current_ui,
                    scopes=scopes,
                    bsh_diagnostics=bsh_diagnostics,
                    region_anchors=region_anchors,
                    preview_image_base64=last_preview_b64,
                    preview_mime_type=last_preview_mime,
                    spec_v25=self.spec_v25,
                    skill_profile=skill_profile,
                )
                turn = self.vlm_client.next_turn(
                    telemetry,
                    step_idx,
                    convergence_requested=convergence_needed,
                )
                if not isinstance(turn, dict):
                    raise AdapterError("VLM turn must be a dict", "processing_error")

                action = turn.get("action")
                if action == "done":
                    result.turns.append({"step": step_idx, "action": "done"})
                    break

                if action == "render_preview":
                    override_in = turn.get("adjustments_override") or {}
                    ov_changes = override_in.get("changes") or {}
                    sanitized_ov, _, clamped_ov = sanitize_and_clamp_changes(
                        changes=ov_changes,
                        mode="diff",
                        current_ui_state=current_ui,
                        spec_v25=self.spec_v25,
                        rendition=rendition,
                    )
                    override_payload = {"units": override_in.get("units", "ui"), "changes": sanitized_ov}
                    if "mask_stack" in override_in and override_in["mask_stack"] is not None:
                        override_payload["mask_stack"] = override_in["mask_stack"]
                    prev_resp = self.backend.render_preview(
                        target_photo_path=photo_path or None,
                        adjustments_override=override_payload,
                    )
                    if isinstance(prev_resp.get("image_base64"), str):
                        last_preview_b64 = prev_resp["image_base64"]
                        last_preview_mime = "image/png" if prev_resp.get("format") == "png" else "image/jpeg"
                    result.zero_write_previews_executed += 1
                    result.plan_steps_executed += 1
                    result.turns.append({
                        "step": step_idx,
                        "action": "render_preview",
                        "zero_write": bool(prev_resp.get("zero_write", True)),
                        "clamped_fields": clamped_ov,
                    })
                    continue

                if action != "apply_edits":
                    raise AdapterError(f"Unsupported darkroom action: {action}", "invalid_argument")

                is_conv = bool(convergence_needed or turn.get("is_convergence_step", False))
                if is_conv and result.convergence_steps_executed >= self.max_convergence_steps:
                    break

                mode = str(turn.get("mode") or "diff")
                units = str(turn.get("units") or "ui")
                if units != "ui":
                    raise AdapterError("Darkroom #784 orchestrator requires units='ui'", "invalid_argument")

                sanitized_changes, next_ui, clamped = sanitize_and_clamp_changes(
                    changes=turn.get("changes") or {},
                    mode=mode,
                    current_ui_state=current_ui,
                    spec_v25=self.spec_v25,
                    rendition=rendition,
                )
                for fid in clamped:
                    if fid not in result.clamped_or_scrubbed_fields:
                        result.clamped_or_scrubbed_fields.append(fid)

                turn_confirm = bool(confirm_large_jump or turn.get("confirm_large_jump", False))
                check_large_jump(
                    sanitized_changes=sanitized_changes,
                    mode=mode,
                    current_ui_state=current_ui,
                    confirm_large_jump=turn_confirm,
                    confirm_callback=self.confirm_callback,
                )

                self._check_cancelled()
                prov = _validate_provenance(
                    turn.get("provenance"),
                    default_note=redact_secrets(str(turn.get("source_note") or intent[:120]), self._secrets),
                )
                mask_stack = turn.get("mask_stack")
                apply_resp = self.backend.apply_edits(
                    session_id=session_id,
                    target_photo_path=photo_path or None,
                    mode=mode,
                    units="ui",
                    changes=sanitized_changes,
                    mask_stack=mask_stack,
                    confirm_large_jump=turn_confirm,
                    provenance=prov,
                    undo_group_label=f"Agent: {prov['source_note'][:64] or 'Darkroom Edit'}",
                )
                next_ui, mask_stack, refused = settle_image_masks(apply_resp, current_ui=current_ui, next_ui=next_ui, mask_stack=mask_stack)
                clamped += [fid for fid in refused if fid not in clamped]
                result.clamped_or_scrubbed_fields += [fid for fid in refused if fid not in result.clamped_or_scrubbed_fields]
                current_ui = next_ui
                result.final_ui_state = dict(current_ui)
                result.final_source_kind = prov["source_kind"]
                mask_edit = apply_resp.get("mask_edit")
                if isinstance(mask_edit, dict) and mask_edit.get("reason") == "changed_since_read":
                    # The window takes edits of these layers again only after a new get_state.
                    current_ui = dict(self.backend.get_state().get("state_ui") or {})
                    result.final_ui_state = dict(current_ui)
                if mask_stack is not None:
                    result.final_mask_stack = mask_stack
                    if not isinstance(mask_edit, dict) or any(mask_edit.get(key) for key in ("added", "changed", "removed")):
                        result.undo_reverts_mask_stack_v1 = True
                if result.baseline_snapshot_id is None:
                    # A null id means nothing has changed in this session yet, so there is no snapshot and nothing to undo.
                    snapshot_id = apply_resp.get("baseline_snapshot_id", f"baseline-{session_id}")
                    result.baseline_snapshot_id = snapshot_id
                    result.baseline_snapshot_count = result.undo_steps_to_initial = int(snapshot_id is not None)
                if is_conv:
                    result.convergence_steps_executed += 1
                else:
                    result.plan_steps_executed += 1

                scopes = self.backend.get_scopes(target_photo_path=photo_path or None)
                result.final_scopes = dict(scopes)
                turn_record: dict[str, Any] = {
                    "step": step_idx, "action": "apply_edits", "is_convergence_step": is_conv,
                    "clamped_fields": clamped, "baseline_snapshot_id": result.baseline_snapshot_id, "provenance": prov,
                }
                if isinstance(mask_edit, dict):
                    turn_record["mask_edit"] = mask_edit
                result.turns.append(turn_record)

                if is_conv:
                    break
                convergence_needed, convergence_reasons = needs_auto_convergence(scopes)
                if not convergence_needed:
                    break

        except (IpcClientError, AdapterError) as exc:
            result.ok = False
            result.error_code = exc.code
            result.error_message = redact_secrets(str(exc), self._secrets)

        return result

    async def run_async(
        self,
        *,
        intent: str,
        session_id: str,
        region_anchors: list[RegionAnchor | dict[str, Any]] | None = None, bsh_diagnostics: dict[str, Any] | None = None,
        confirm_large_jump: bool = False, skill_profile: str = "auto",
    ) -> DarkroomSessionResult:
        return await asyncio.to_thread(
            self.run, intent=intent, session_id=session_id, region_anchors=region_anchors,
            bsh_diagnostics=bsh_diagnostics, confirm_large_jump=confirm_large_jump, skill_profile=skill_profile,
        )
