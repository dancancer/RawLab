from contextlib import asynccontextmanager
import json
from typing import Any, Literal

from mcp.server.lowlevel import Server
from mcp.server.stdio import stdio_server
from mcp.types import CallToolResult, ListToolsResult, TextContent, Tool
from pydantic import BaseModel, ConfigDict, Field, ValidationError, model_validator

from .adapter import AdapterError, CliAdapter, Envelope, failure, load_agent_spec_v25, load_takeover_agent_spec_v25
from .config import ServerConfig
from .gui_sync import NEW_PHOTO_PROCESSING_VERSION
from .tone_curve_spec import (
    MAX_RECIPE_SCHEMA_VERSION,
    TONE_CURVE_ALGORITHMS,
    TONE_CURVE_BY_ALGORITHM,
    TONE_CURVE_PRESET_DOC_SUFFIX,
    TONE_CURVE_SYNC_DOC_SUFFIX,
    TONE_CURVE_V30_OPTIONAL_KEYS,
)


_AGENT_SPEC_V25 = load_agent_spec_v25()
_TAKEOVER_SPEC_V25 = load_takeover_agent_spec_v25()
MAX_PROCESSING_VERSION = 5
_V25_CAPABILITIES = _AGENT_SPEC_V25["capabilities"]
_V25_PARAMETERS = _AGENT_SPEC_V25["parameters"]
_V25_TAKEOVER_PARAMETERS = _TAKEOVER_SPEC_V25["parameters"]
_V25_TRANSFERABLE_FIELDS = tuple(
    fid for fid, desc in _V25_PARAMETERS.items() if desc.get("transferable")
)


class Arguments(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)


class RecipeArguments(Arguments):
    recipe_path: str = Field(
        min_length=1,
        description=(
            "Absolute path to an existing recipe JSON file in a version advertised by the capabilities tool "
            "(up to SDR v25, including calibration, point_color, selective_color, bw, texture, grain presets, halation, bloom, sharpen_v2, defringe, local_masks, spot_heal, raw_detail, tiff_export, and input_profile; optical_diffusion and film_emulsion from v21)"
        ),
    )


class InfoArguments(Arguments):
    image_path: str = Field(min_length=1, description="Absolute path to an existing input image")


class PreviewArguments(RecipeArguments):
    output_path: str = Field(min_length=1, description="New absolute preview path within an allowed write root")
    long_edge: int = Field(default=1280, ge=1, le=4294967295, description="Maximum preview edge in pixels")


class DiagnoseArguments(Arguments):
    image_path: str | None = Field(default=None, min_length=1, description="Absolute path to an existing input image inside an allowed read root")
    recipe_path: str | None = Field(default=None, min_length=1, description="Absolute path to an existing recipe JSON file inside an allowed read root")
    samples: list[str] = Field(default_factory=list, max_length=16, description="Optional repeatable normalized region probes formatted as 'x,y[,label]'")
    long_edge: int = Field(default=1024, ge=1, le=4294967295, description="Analysis long edge in pixels")

    @model_validator(mode="after")
    def _validate_target(self):
        if bool(self.image_path) == bool(self.recipe_path):
            raise ValueError("Specify exactly one of image_path or recipe_path")
        return self


class CatalogLooksArguments(Arguments):
    category: Literal["all", "master_recipe", "fuji_flog2", "bundled", "hdr"] = Field(
        default="all",
        description="Filter catalog entries by look category",
    )
    query: str | None = Field(default=None, description="Optional case-insensitive substring filter")


_V014_TRANSFER_FIELDS = (
    "color.calibration.shadow_tint",
    "color.calibration.red_hue",
    "color.calibration.red_saturation",
    "color.calibration.green_hue",
    "color.calibration.green_saturation",
    "color.calibration.blue_hue",
    "color.calibration.blue_saturation",
    "color.point_color",
    "color.selective_color",
    "color.bw.enabled",
    "color.bw.mixer",
    "effects.texture",
    "effects.grain.tone_curve",
    "effects.grain.format_preset",
    "effects.halation.amount",
    "effects.halation.threshold",
    "effects.halation.radius",
    "effects.halation.hue",
    "effects.bloom.amount",
    "effects.bloom.threshold",
    "effects.bloom.radius",
    "detail.sharpening.luminance_v2",
    "detail.sharpening.radius",
    "detail.sharpening.detail",
    "detail.sharpening.masking",
    "geometry.lens.defringe_purple_amount",
    "geometry.lens.defringe_purple_hue",
    "geometry.lens.defringe_green_amount",
    "geometry.lens.defringe_green_hue",
)

_V014_ADJUSTMENT_KEYS = (
    "texture",
    "calibration",
    "point_color",
    "selective_color",
    "bw",
    "sharpen_v2",
    "film_optics",
    "photo_effects",
    "lens_correction",
    "master_recipe_settings_version",
)

_V016_ADJUSTMENT_KEYS = (
    "local_masks",
    "spot_heal",
)


class SavePresetArguments(Arguments):
    name: str = Field(min_length=1, description="User-visible preset name (trimmed and normalized to NFC)")
    values: dict[str, Any] = Field(
        min_length=1,
        description=(
            "RawLab adjustment transfer field map (validated by CLI against the v0.14.0 adjustment spec). "
            "Includes SDR v0.14.0 fields: color.calibration.* (-100..100), "
            "color.point_color ({swatches: [<=8 dicts with src_hue [0,360), src_saturation/src_luminance [0,1], "
            "hue_shift/saturation_shift/luminance_shift/variance [-100,100], range/hue_range/sat_range/lum_range [0,100], enabled]}), "
            "color.selective_color ({method: 'relative'|'absolute', bands: {reds..blacks: {cyan, magenta, yellow, black}}}), "
            "color.bw.enabled, color.bw.mixer ({red..magenta: [-100,100]}), effects.texture (-100..100), "
            "effects.grain.tone_curve ('legacy'|'negative_asymmetric'), effects.grain.format_preset ('custom'|'135'|'120'), "
            "effects.halation.{amount,threshold,radius,hue}, effects.bloom.{amount,threshold,radius}, "
            "detail.sharpening.{luminance_v2,radius,detail,masking}, and "
            "geometry.lens.{defringe_purple_amount,defringe_purple_hue,defringe_green_amount,defringe_green_hue}."
            + TONE_CURVE_PRESET_DOC_SUFFIX
        ),
        json_schema_extra={
            "x_v014_transfer_fields": list(_V014_TRANSFER_FIELDS),
            "x_v25_capabilities": _V25_CAPABILITIES,
            "x_v25_transfer_fields": list(_V25_TRANSFERABLE_FIELDS),
            "x_v30_tone_curve_optional_keys": list(TONE_CURVE_V30_OPTIONAL_KEYS),
            "x_v30_tone_curve_algorithms": list(TONE_CURVE_ALGORITHMS),
            "x_v30_tone_curve_by_algorithm": TONE_CURVE_BY_ALGORITHM,
        },
    )
    is_raw: bool | None = Field(default=None, description="Whether source adjustments came from a RAW image (defaults to false for HDR presets, true for SDR)")
    processing_version: int = Field(default=NEW_PHOTO_PROCESSING_VERSION, ge=1, le=MAX_PROCESSING_VERSION, description=f"RawLab SDR processing version of the source (1..{MAX_PROCESSING_VERSION})")
    overwrite: bool = Field(default=False, description="Allow overwriting an existing preset with the same normalized name")
    recipe_context: dict[str, Any] | None = Field(
        default=None,
        description="Optional recipe context {id, strength, settings_version (2..6), recipe_overlay? ({id, exposure, highlights, shadows, tint} required when settings_version >= 6)}",
    )
    hdr_processing_version: int | None = Field(default=None, ge=1, le=10, description="Optional HDR processing version when saving an HDR preset (1..10)")


class SyncPhotoEditArguments(Arguments):
    photo_path: str = Field(min_length=1, description="Absolute path to the photo inside an allowed read root")
    adjustments: dict[str, Any] = Field(
        description=(
            "Adjustment parameter map to persist to Edits/edits.json (preserves untouched orthogonal fields such as "
            "hdr, aiDenoiseEnabled, aiDenoiseBlend, lutID, and unknown future fields; pass null or default values to reset/omit optional blocks). "
            "Supports v0.14.0 keys: texture (-100..100), "
            "calibration ({shadow_tint, red_hue, red_saturation, green_hue, green_saturation, blue_hue, blue_saturation}), "
            "point_color ({swatches: [...] }), selective_color ({method, bands}), bw ({enabled, mixer}), "
            "sharpen_v2 ({luminance_v2, radius, detail, masking}), "
            "film_optics ({halation_amount, halation_threshold, halation_radius, halation_hue, bloom_amount, bloom_threshold, bloom_radius}), "
            "photo_effects (including grain_tone_curve, grain_format_preset), "
            "lens_correction (including defringe_purple_amount/hue, defringe_green_amount/hue), "
            "optical_diffusion, film_emulsion, "
            "master_recipe_settings_version (2..6; defaults to 6 for new/switched master recipes and preserves existing version on same-recipe incremental updates), "
            "recipe_overlay ({id, exposure [-5,5], highlights [-1,1], shadows [-1,1], tint [-150,150]} or null; requires matching master_recipe_id and version >= 6), and "
            "v0.16.0 SDR v22 keys: local_masks ({layers: [...] }) and spot_heal ({items: [...] }). "
            "processing_version is 1..5 (macOS and Windows desktop stores); when omitted, an existing edit keeps its version and "
            "a photo without one starts like a new photo in the editors (version 5, plus light color noise reduction on RAW except X3F); raw_detail ('on'|'off', default 'on') "
            "applies to RAW photos at processing_version >= 4 only and is reset to 'on' when the version moves below 4."
            + TONE_CURVE_SYNC_DOC_SUFFIX
        ),
        json_schema_extra={
            "x_v014_adjustment_keys": list(_V014_ADJUSTMENT_KEYS),
            "x_v016_adjustment_keys": list(_V016_ADJUSTMENT_KEYS),
            "x_v25_capabilities": _V25_CAPABILITIES,
            "x_v30_tone_curve_optional_keys": list(TONE_CURVE_V30_OPTIONAL_KEYS),
            "x_v30_tone_curve_algorithms": list(TONE_CURVE_ALGORITHMS),
            "x_v30_tone_curve_by_algorithm": TONE_CURVE_BY_ALGORITHM,
        },
    )
    film_id: str = Field(default="", description="Optional film LUT identifier (empty, builtin:<name>, or managed UUID)")
    master_recipe_id: str | None = Field(default=None, description="Optional MasterRecipe ID (e.g. hamada_daylight_v2)")
    from_original: bool = Field(
        default=False,
        description="Reset the 5 base adjustments (exposure, temperature, tint, highlights, shadows) to photo defaults before applying the recipe/adjustments",
    )
    source_kind: Literal["user", "agent_mcp", "agent_cli", "agent_assistant"] = Field(
        default="agent_mcp",
        description="Provenance source_kind recorded on edit_records (defaults to 'agent_mcp')",
    )
    source_note: str | None = Field(
        default=None,
        max_length=512,
        description="Optional provenance note (valid UTF-8 without NUL bytes, max 512 Unicode characters)",
    )
    source_timestamp_ms: int | None = Field(
        default=None,
        ge=0,
        description="Optional non-negative Unix millisecond timestamp for provenance",
    )
    auto_snapshot: bool | None = Field(
        default=None,
        description="Optional pre-apply auto-snapshot toggle (defaults to true for agent source_kind, false for user)",
    )
    snapshot_session_id: str | None = Field(
        default=None,
        min_length=1,
        description="Optional session ID to record at most 1 pre-session baseline snapshot",
    )
    snapshot_name: str | None = Field(
        default=None,
        min_length=1,
        description="Optional auto-snapshot display name (defaults to 'Before agent edit')",
    )


_SNAPSHOT_PLATFORMS = Literal["canonical", "macos", "ios", "windows", "android"]


class ListEditSnapshotsArguments(Arguments):
    photo_key: str = Field(min_length=1, description="Absolute path/photo key within an allowed read root")
    rendition: Literal["sdr", "hdr", ""] = Field(default="", description="Optional rendition filter: 'sdr', 'hdr', or '' for both")
    platform: _SNAPSHOT_PLATFORMS | None = Field(default=None, description="Optional target store platform override")


class GetEditSnapshotArguments(Arguments):
    snapshot_id: str = Field(min_length=1, description="Canonical lowercase UUIDv4 snapshot_id")
    platform: _SNAPSHOT_PLATFORMS | None = Field(default=None, description="Optional target store platform override")


class CreateEditSnapshotArguments(Arguments):
    photo_key: str = Field(min_length=1, description="Absolute path/photo key within an allowed read root")
    rendition: Literal["sdr", "hdr"] = Field(description="Snapshot rendition: 'sdr' or 'hdr'")
    name: str = Field(min_length=1, description="User-visible snapshot name (trimmed and normalized to NFC)")
    payload: dict[str, Any] = Field(min_length=1, description="Canonical V2, Apple PhotoEditState, or Windows SavedEdit payload object")
    schema_version: int = Field(default=23, ge=1, le=MAX_RECIPE_SCHEMA_VERSION, description=f"Edit/Transfer schema version (1..{MAX_RECIPE_SCHEMA_VERSION})")
    snapshot_id: str | None = Field(default=None, description="Optional lowercase UUIDv4 snapshot_id")
    platform: _SNAPSHOT_PLATFORMS | None = Field(default=None, description="Optional target store platform override")


class ProbeCameraInputProfileArguments(Arguments):
    dcp_path: str = Field(min_length=1, description="Absolute path to a .dcp file within an allowed read root")
    raw_path: str | None = Field(default=None, description="Optional absolute path to a RAW file within an allowed read root for camera compatibility check")


class ListDngEmbeddedProfilesArguments(Arguments):
    dng_path: str = Field(min_length=1, description="Absolute path to a DNG file within an allowed read root")


class RenameEditSnapshotArguments(Arguments):
    snapshot_id: str = Field(min_length=1, description="Canonical lowercase UUIDv4 snapshot_id")
    name: str = Field(min_length=1, description="New user-visible snapshot name (trimmed and normalized to NFC)")
    platform: _SNAPSHOT_PLATFORMS | None = Field(default=None, description="Optional target store platform override")


class DeleteEditSnapshotArguments(Arguments):
    snapshot_id: str = Field(min_length=1, description="Canonical lowercase UUIDv4 snapshot_id")
    platform: _SNAPSHOT_PLATFORMS | None = Field(default=None, description="Optional target store platform override")


class InspectXmpArguments(Arguments):
    xmp_path: str = Field(min_length=1, description="Absolute path to a read-only Adobe .xmp preset or enhanced profile within an allowed read root")
    output_look_path: str | None = Field(default=None, description="Optional .cube output path when converting an Enhanced Profile (RGBTable/LookTable)")
    overwrite: bool = Field(default=False, description="Allow overwriting output_look_path if it already exists")


class ImportXmpPresetArguments(Arguments):
    xmp_path: str = Field(min_length=1, description="Absolute path to a read-only Adobe parametric .xmp preset within an allowed read root")
    name: str | None = Field(default=None, description="Optional preset name override (defaults to XMP name or filename stem)")
    is_raw: bool | None = Field(default=None, description="Optional RAW target override (defaults to inspected preset_payload.source.is_raw)")
    processing_version: int | None = Field(default=None, ge=1, le=MAX_PROCESSING_VERSION, description=f"Optional desktop processing version (1..{MAX_PROCESSING_VERSION}; defaults to inspected preset_payload.source.processing_version = 5)")
    overwrite: bool = Field(default=False, description="Allow overwriting an existing preset of the same name")


READ_ONLY_TOOL_SPECS = {
    "capabilities": (Arguments, "capabilities", "Read negotiated capabilities of the configured RawLab CLI."),
    "validate_recipe": (RecipeArguments, "validate_recipe", "Validate a recipe (up to SDR v30, including hue_preserving tone curve algorithm/refine_saturation, capture_sharpening, camera input_profile, 16-bit TIFF output, wide-gamut export color_space, raw_detail, local_masks/spot_heal, and Analog fields) and return its normalized CLI representation."),
    "image_info": (InfoArguments, "info", "Read image metadata (including RAW focus_point coordinates and availability status) without rendering or modifying the image."),
    "render_preview": (PreviewArguments, "preview", "Render a recipe preview into a new file without overwriting an existing output."),
    "export_photo": (RecipeArguments, "export", "Export a recipe into its output path without overwriting an existing output."),
    "diagnose_image": (
        DiagnoseArguments,
        "analyze",
        "Compute native B->S->H telemetry, portrait skin & variance checks, and v0.14.0 guidance "
        "(point_color, calibration, texture, sharpening luminance_v2/masking, halation/bloom, negative_asymmetric grain, "
        "selective_color, bw.mixer, and lens defringe) on an image or recipe without writing output files.",
    ),
    "list_catalog_looks": (CatalogLooksArguments, "list_catalog_looks", "List bundled Master Recipes, Fuji F-Log2, SDR, and HDR looks from the RawLab catalog."),
    "inspect_xmp": (
        InspectXmpArguments,
        "import_xmp",
        "Inspect a read-only Adobe .xmp preset or Enhanced Profile (with optional .cube export for RGBTable/LookTable) without writing sidecar files.",
    ),
    "probe_camera_input_profile": (
        ProbeCameraInputProfileArguments,
        "probe_input_profile",
        "Probe and validate a standalone .dcp camera input profile (and optionally check camera/source compatibility against a RAW file).",
    ),
    "list_dng_embedded_profiles": (
        ListDngEmbeddedProfilesArguments,
        "list_dng_profiles",
        "List embedded camera input profiles (IFD0 and ExtraCameraProfiles tag 50933) inside a DNG file.",
    ),
}

GUI_SYNC_TOOL_SPECS = {
    "save_preset": (
        SavePresetArguments,
        "save_preset",
        "Save or overwrite a user preset (including all 29 SDR v0.14.0 transfer fields) in Presets/presets.json inside --data-dir (requires --enable-gui-sync).",
    ),
    "sync_photo_edit": (
        SyncPhotoEditArguments,
        "sync_photo_edit",
        "Persist non-destructive SDR edits (including v0.14.0 blocks, v0.16.0 v22 local_masks/spot_heal, v27 capture_sharpening, and explicit null/default resets while preserving hdr/aiDenoise/lutID and unknown fields) "
        "to desktop Edits/edits.json inside --data-dir (requires --enable-gui-sync).",
    ),
    "list_edit_snapshots": (
        ListEditSnapshotsArguments,
        "snapshots_list",
        "List named edit snapshots (and any quarantined corrupt rows) for a photo inside --data-dir, with image masks described without their data (requires --enable-gui-sync).",
    ),
    "get_edit_snapshot": (
        GetEditSnapshotArguments,
        "snapshots_get",
        "Fetch a single named edit snapshot by snapshot_id from Edits/edits.db inside --data-dir (requires --enable-gui-sync).",
    ),
    "create_edit_snapshot": (
        CreateEditSnapshotArguments,
        "snapshots_create",
        "Create a named SDR or HDR edit snapshot in Edits/edits.db inside --data-dir (requires --enable-gui-sync).",
    ),
    "rename_edit_snapshot": (
        RenameEditSnapshotArguments,
        "snapshots_rename",
        "Rename an existing healthy named edit snapshot inside --data-dir (requires --enable-gui-sync).",
    ),
    "delete_edit_snapshot": (
        DeleteEditSnapshotArguments,
        "snapshots_delete",
        "Delete an edit snapshot (healthy or quarantined) by snapshot_id inside --data-dir (requires --enable-gui-sync).",
    ),
    "import_xmp_preset": (
        ImportXmpPresetArguments,
        "import_xmp_preset",
        "Import mapped parametric adjustments from an Adobe .xmp preset into Presets/presets.json inside --data-dir without writing sidecars (requires --enable-gui-sync).",
    ),
}

class TakeoverWindowArguments(Arguments):
    window_id: str | None = Field(default=None, min_length=1, description="Optional desktop window ID for multi-window disambiguation")


class TakeoverCapabilitiesArguments(TakeoverWindowArguments):
    include_local_spec: bool = Field(default=False, description="Return local v25 self-describing parameter spec without requiring a running window")


class TakeoverApplyEditsArguments(TakeoverWindowArguments):
    session_id: str | None = Field(default=None, min_length=1, description="Active window takeover session ID")
    target_photo_path: str | None = Field(
        default=None,
        min_length=1,
        description=(
            "Photo the edit was made for (photo_path from takeover_get_state). Another open photo refuses the edit with photo_mismatch, "
            "a photo switch during the approval with photo_changed. Default: the photo last read"
        ),
    )
    mode: Literal["diff", "absolute"] = Field(default="diff", description="Edit application mode: 'diff' or 'absolute'")
    units: Literal["ui", "protocol"] = Field(default="ui", description="Value coordinate space: 'ui' (recommended) or 'protocol'")
    changes: dict[str, Any] = Field(
        min_length=1,
        description="Map of v25 field_id -> value (validated against agent_spec_v25.json parameter descriptors)",
        json_schema_extra={"x_v25_parameters": sorted(_V25_TAKEOVER_PARAMETERS.keys())},
    )
    mask_stack: list[dict[str, Any]] | None = Field(
        default=None,
        description=(
            "Optional differential list of Mask Stack v1 layer changes: unnamed layers, components, sliders, and curves stay untouched, "
            "unknown or omitted ids add a new layer at the end, and deleting requires {\"id\":\"...\",\"remove\":true}. "
            "Examples — change: [{\"id\":\"mask-1\",\"adjustments\":{\"light.exposure\":-0.4}}]; "
            "add: [{\"id\":\"sky\",\"kind\":\"linear_gradient\",\"adjustments\":{\"light.exposure\":-0.5}}]; "
            "remove: [{\"id\":\"mask-1\",\"remove\":true}]. "
            "Call takeover_get_state before naming an existing layer: if the user has changed or deleted a named layer since then, the mask part is left out, "
            "local.masks is in clamped_fields, and mask_edit.reason is changed_since_read. Then read again and base the edit on the masks you get."
        ),
    )
    confirm_large_jump: bool = Field(default=False, description="Explicit user confirmation for |ΔEV| > 2.0 or |Δshadows| > 55.0")
    provenance: dict[str, Any] | None = Field(default=None, description="Provenance metadata {source_kind, source_note, source_timestamp_ms}")
    undo_group_label: str | None = Field(default=None, min_length=1, description="Human-readable label for the single-step atomic Undo group")


class TakeoverRenderPreviewArguments(TakeoverWindowArguments):
    target_photo_path: str | None = Field(default=None, min_length=1, description="Optional target photo path")
    max_edge_px: int | None = Field(default=None, ge=1, le=16384, description="Maximum preview long edge in pixels")
    format: Literal["png", "jpeg"] | None = Field(default=None, description="Preview image format")
    adjustments_override: dict[str, Any] | None = Field(default=None, description="Temporary zero-write adjustment override {units, changes, mask_stack}")


class TakeoverGetScopesArguments(TakeoverWindowArguments):
    target_photo_path: str | None = Field(default=None, min_length=1, description="Optional target photo path")
    roi_normalized: dict[str, float] | None = Field(default=None, description="Optional normalized ROI {x, y, w, h}")
    include_histogram: bool = Field(default=True, description="Include histogram telemetry")
    include_skin_anchor: bool = Field(default=True, description="Include skin anchor evaluation")


class TakeoverSessionArguments(TakeoverWindowArguments):
    session_id: str | None = Field(default=None, min_length=1, description="Optional takeover session ID")


class DarkroomAssistArguments(TakeoverWindowArguments):
    intent: str = Field(min_length=1, description="Natural-language #784 darkroom adjustment request")
    session_id: str = Field(default="darkroom-assist-1", min_length=1, description="Session ID for single pre-session baseline snapshot")
    provider: Literal["openai_compatible", "local_vlm", "anthropic", "gemini"] = Field(
        default="local_vlm",
        description="VLM backend provider (local_vlm uses localhost; cloud BYOK requires offline_only=false and upload_consent_granted=true)",
    )
    endpoint: str = Field(default="http://127.0.0.1:11434/v1/chat/completions", min_length=1, description="VLM HTTP endpoint URL")
    model: str = Field(default="qwen2.5-vl:7b", min_length=1, description="VLM model name")
    api_key: str | None = Field(default=None, description="Optional BYOK API key (never logged or returned)")
    offline_only: bool = Field(default=True, description="Enforce zero outbound network calls (blocks cloud VLM endpoints)")
    upload_consent_granted: bool = Field(default=False, description="Explicit first-upload consent flag for cloud VLM providers")
    region_anchors: list[dict[str, Any]] | None = Field(default=None, max_length=4, description="Up to 4 normalized {x, y, label} region anchors")
    confirm_large_jump: bool = Field(default=False, description="Explicit confirmation for |ΔEV| > 2.0 or |Δshadows| > 55.0")
    skill_profile: Literal[
        "auto", "portrait_skin", "landscape_depth", "japanese_airy", "analog_film", "night_cinema", "monochrome_zen"
    ] = Field(default="auto", description="Built-in B->S->H darkroom grading skill scene profile")
    custom_skill_path: str | None = Field(default=None, description="Optional path to a custom Markdown skill file within an allowed read root")


TAKEOVER_TOOL_SPECS = {
    "takeover_capabilities": (
        TakeoverCapabilitiesArguments,
        "takeover_capabilities",
        "Query v25 self-describing capabilities and parameter descriptors from a live desktop window takeover IPC session (requires --enable-takeover).",
    ),
    "takeover_get_state": (
        TakeoverWindowArguments,
        "takeover_get_state",
        "Read current photo state, provenance, and active session info from a live desktop window (requires --enable-takeover).",
    ),
    "takeover_apply_edits": (
        TakeoverApplyEditsArguments,
        "takeover_apply_edits",
        "Apply UI/protocol edits with provenance and pre-session baseline auto-snapshot via desktop window takeover IPC (requires --enable-takeover).",
    ),
    "takeover_render_preview": (
        TakeoverRenderPreviewArguments,
        "takeover_render_preview",
        "Render a zero-write preview from a live desktop window with optional adjustments_override (requires --enable-takeover).",
    ),
    "takeover_get_scopes": (
        TakeoverGetScopesArguments,
        "takeover_get_scopes",
        "Inspect live desktop scopes (clipping, oversaturation, luma, skin anchor, histogram) via IPC (requires --enable-takeover).",
    ),
    "takeover_release": (
        TakeoverSessionArguments,
        "takeover_release",
        "Release the active window takeover session and unlock desktop editing controls (requires --enable-takeover).",
    ),
    "takeover_stop": (
        TakeoverSessionArguments,
        "takeover_stop",
        "Stop the active window takeover session and unlock desktop editing controls (requires --enable-takeover).",
    ),
    "darkroom_assist": (
        DarkroomAssistArguments,
        "darkroom_assist",
        "Run #784 natural-language darkroom orchestrator over a live desktop takeover session with 4-fold guardrails and bounded auto-convergence (requires --enable-takeover).",
    ),
}


TOOL_SPECS = READ_ONLY_TOOL_SPECS


def create_server(adapter: CliAdapter) -> Server:
    active_tools = dict(READ_ONLY_TOOL_SPECS)
    if adapter.config.enable_gui_sync:
        active_tools.update(GUI_SYNC_TOOL_SPECS)
    if adapter.config.enable_takeover:
        active_tools.update(TAKEOVER_TOOL_SPECS)

    @asynccontextmanager
    async def lifespan(server):
        try:
            await adapter.start()
            yield None
        finally:
            await adapter.close()

    async def list_tools(context, params):
        return ListToolsResult(tools=[
            Tool(name=name, description=description, input_schema=model.model_json_schema())
            for name, (model, _, description) in active_tools.items()
        ])

    async def call_tool(context, params):
        spec = active_tools.get(params.name)
        if spec is None:
            envelope = failure(params.name, AdapterError("Unknown tool"))
        else:
            model, command, _ = spec
            try:
                arguments = model.model_validate(params.arguments or {}).model_dump()
                if params.name == "capabilities":
                    envelope = Envelope(command, True, adapter.capabilities.result)
                else:
                    envelope = await getattr(adapter, params.name)(**arguments)
            except ValidationError as error:
                envelope = failure(command, AdapterError(str(error)))
        value = envelope.as_dict()
        return CallToolResult(
            content=[TextContent(type="text", text=json.dumps(value, ensure_ascii=False, allow_nan=False))],
            structured_content=value,
            is_error=not envelope.ok,
        )

    return Server("rawlab-mcp", version="0.1.0", lifespan=lifespan,
                  on_list_tools=list_tools, on_call_tool=call_tool)


async def serve(config: ServerConfig):
    server = create_server(CliAdapter(config))
    async with stdio_server() as (read_stream, write_stream):
        await server.run(read_stream, write_stream, server.create_initialization_options())
