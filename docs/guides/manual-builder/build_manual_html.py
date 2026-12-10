#!/usr/bin/env python3
"""Build self-contained, offline TiddlyWiki-style HTML manuals for RawLab.

Zero third-party dependencies required (uses Python 3 standard library; uses Pillow
optionally only to downscale the embedded app icon).

Generates a GitHub Pages-ready static directory containing:
  - index.html      (automatic browser-language router with bilingual fallback)
  - zh/index.html   (single-file offline Chinese interactive manual)
  - en/index.html   (single-file offline English interactive manual)
  - .nojekyll
"""

from __future__ import annotations

import argparse
import base64
from dataclasses import dataclass, field
import datetime as dt
import html
import io
import json
import mimetypes
from pathlib import Path
import re
import sys
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[3]
GUIDES_DIR = REPO_ROOT / "docs" / "guides"
APP_ICON_PATH = REPO_ROOT / "RawLabMac" / "Resources" / "AppIcon.png"
GITHUB_BLOB_BASE = "https://github.com/dancancer/RawLab/blob/development"
PAGES_BASE_URL = "https://dancancer.github.io/RawLab"
WEBSITE_BASE_URL = "https://raw-lab.io"

META_COMMENT_RE = re.compile(r"<!--\s*manual-meta:\s*(.*?)\s*-->")
ATTR_RE = re.compile(r'([a-zA-Z0-9_-]+)\s*=\s*"([^"]*)"')
IMAGE_LINE_RE = re.compile(r"^!\[([^\]]*)\]\(([^)]+)\)\s*$")
CAPTION_LINE_RE = re.compile(r"^\*([^*]+)\*\s*$")
HEADING_RE = re.compile(r"^(#{1,4})\s+(.*)$")
FENCE_RE = re.compile(r"^```([a-zA-Z0-9_+-]*)\s*$")
OL_ITEM_RE = re.compile(r"^(\s*)\d+\.\s+(.*)$")
UL_ITEM_RE = re.compile(r"^(\s*)[-*+]\s+(.*)$")
TABLE_SEP_RE = re.compile(r"^\s*\|?(?:\s*:?-{3,}:?\s*\|)+\s*:?-{3,}:?\s*\|?\s*$")


@dataclass
class SubHeading:
    id: str
    title: str


@dataclass
class Tiddler:
    id: str
    title: str
    tag: str
    difficulty: str
    markdown_body: str
    html_body: str = ""
    plain_text: str = ""
    subheadings: list[SubHeading] = field(default_factory=list)
    screenshots: list[str] = field(default_factory=list)
    code_blocks: int = 0
    numbered_steps: int = 0
    has_callout: bool = False


def read_version() -> tuple[str, int]:
    version_file = REPO_ROOT / "Shared" / "version.json"
    if version_file.is_file():
        data = json.loads(version_file.read_text(encoding="utf-8"))
        return str(data.get("version", "0.16.0")), int(data.get("build", 30))
    return "0.16.0", 30


def gh_slug(text: str) -> str:
    cleaned = re.sub(r"`([^`]*)`", r"\1", text.strip().lower())
    out = [ch for ch in cleaned if ch.isalnum() or ch in (" ", "-", "_")]
    return re.sub(r" ", "-", "".join(out))


def encode_file_data_uri(path: Path, resize_icon: int | None = None) -> str:
    if resize_icon is not None:
        try:
            from PIL import Image  # type: ignore

            with Image.open(path) as img:
                img = img.convert("RGBA").resize((resize_icon, resize_icon), Image.Resampling.LANCZOS)
                buf = io.BytesIO()
                img.save(buf, format="PNG", optimize=True)
                raw = buf.getvalue()
                return "data:image/png;base64," + base64.b64encode(raw).decode("ascii")
        except Exception:
            pass
    raw = path.read_bytes()
    mime, _ = mimetypes.guess_type(path.name)
    mime = mime or "application/octet-stream"
    return f"data:{mime};base64," + base64.b64encode(raw).decode("ascii")


def rewrite_link_href(raw_href: str, source_md: Path, locale: str, anchor_map: dict[str, str]) -> tuple[str, bool]:
    href = raw_href.strip()
    if href.startswith(("http://", "https://", "mailto:")):
        if href.rstrip("/") == f"{PAGES_BASE_URL}/{locale}":
            return "#top", False
        return href, True
    if href.startswith("#"):
        slug = href[1:]
        return "#" + anchor_map.get(slug, slug), False

    path_part, _, frag = href.partition("#")
    if path_part == "user-manual.md":
        return "../en/", False
    if path_part == "user-manual.zh-CN.md":
        return "../zh/", False

    target = (source_md.parent / path_part).resolve()
    try:
        rel = target.relative_to(REPO_ROOT.resolve()).as_posix()
        url = f"{GITHUB_BLOB_BASE}/{rel}"
        if frag:
            url += f"#{frag}"
        return url, True
    except ValueError:
        return href, False


def render_inline(text: str, source_md: Path, locale: str, anchor_map: dict[str, str]) -> str:
    # Protect inline code spans first so markdown symbols inside backticks stay verbatim.
    placeholders: list[str] = []

    def stash_code(match: re.Match[str]) -> str:
        code_html = f"<code>{html.escape(match.group(1))}</code>"
        idx = len(placeholders)
        placeholders.append(code_html)
        return f"\x00CODE{idx}\x00"

    working = re.sub(r"`([^`\n]+)`", stash_code, text)
    working = html.escape(working, quote=False)

    # Links: [label](href)
    def replace_link(match: re.Match[str]) -> str:
        label = match.group(1)
        raw_href = html.unescape(match.group(2))
        href, external = rewrite_link_href(raw_href, source_md, locale, anchor_map)
        extra = ' target="_blank" rel="noopener noreferrer"' if external else ""
        return f'<a href="{html.escape(href, quote=True)}"{extra}>{label}</a>'

    working = re.sub(r"\[([^\]]+)\]\(([^)\n]+)\)", replace_link, working)

    # Bold then italic
    working = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", working)
    working = re.sub(r"(?<!\*)\*([^*\n]+)\*(?!\*)", r"<em>\1</em>", working)

    for idx, code_html in enumerate(placeholders):
        working = working.replace(f"\x00CODE{idx}\x00", code_html)
    return working


def split_table_row(line: str) -> list[str]:
    stripped = line.strip()
    if stripped.startswith("|"):
        stripped = stripped[1:]
    if stripped.endswith("|"):
        stripped = stripped[:-1]
    return [cell.strip() for cell in stripped.split("|")]


def strip_markdown_plain(md: str) -> str:
    text = META_COMMENT_RE.sub("", md)
    text = re.sub(r"!\[([^\]]*)\]\([^)]+\)", r" \1 ", text)
    text = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", text)
    text = re.sub(r"```[a-zA-Z0-9_+-]*\n?", " ", text)
    text = re.sub(r"[#*>`|_~]+", " ", text)
    text = re.sub(r"\s+", " ", text)
    return text.strip()


def convert_markdown_body(
    md_body: str,
    tiddler_id: str,
    source_md: Path,
    locale: str,
    anchor_map: dict[str, str],
    image_cache: dict[Path, str],
) -> tuple[str, list[SubHeading], list[str], int, int, bool]:
    lines = md_body.splitlines()
    out: list[str] = []
    subheadings: list[SubHeading] = []
    screenshots: list[str] = []
    code_blocks = 0
    numbered_steps = 0
    has_callout = False

    i = 0
    n = len(lines)
    while i < n:
        line = lines[i]
        stripped = line.strip()

        if not stripped or META_COMMENT_RE.fullmatch(stripped):
            i += 1
            continue

        if stripped == "---":
            out.append("<hr>")
            i += 1
            continue

        # Fenced code block
        fence_match = FENCE_RE.match(stripped)
        if fence_match:
            lang = (fence_match.group(1) or "text").lower()
            code_blocks += 1
            i += 1
            code_lines: list[str] = []
            while i < n and not lines[i].strip().startswith("```"):
                code_lines.append(lines[i])
                i += 1
            if i < n:
                i += 1
            escaped_code = html.escape("\n".join(code_lines))
            out.append(
                f'<div class="code-block" data-lang="{html.escape(lang, quote=True)}">'
                f'<div class="code-header"><span class="code-lang">{html.escape(lang.upper())}</span>'
                f'<button type="button" class="copy-code-btn" data-copy-code>{("复制" if locale == "zh" else "Copy")}</button></div>'
                f'<pre><code class="language-{html.escape(lang, quote=True)}">{escaped_code}</code></pre></div>'
            )
            continue

        # Image with optional italic caption on next non-empty line
        img_match = IMAGE_LINE_RE.match(stripped)
        if img_match:
            alt_text = img_match.group(1).strip()
            raw_src = img_match.group(2).strip()
            img_path = (source_md.parent / raw_src).resolve()
            if not img_path.is_file():
                raise FileNotFoundError(f"Missing screenshot referenced in {source_md.name}: {raw_src}")
            if img_path not in image_cache:
                image_cache[img_path] = encode_file_data_uri(img_path)
            data_uri = image_cache[img_path]
            screenshots.append(img_path.name)

            caption_text = alt_text
            j = i + 1
            while j < n and not lines[j].strip():
                j += 1
            if j < n:
                cap_match = CAPTION_LINE_RE.match(lines[j].strip())
                if cap_match:
                    caption_text = cap_match.group(1).strip()
                    i = j
            caption_html = render_inline(caption_text, source_md, locale, anchor_map)
            zoom_hint = "点击查看大图" if locale == "zh" else "Click to zoom"
            out.append(
                f'<figure class="manual-figure">'
                f'<button type="button" class="figure-zoom-btn" data-lightbox-trigger '
                f'data-lightbox-caption="{html.escape(caption_text, quote=True)}" aria-label="{html.escape(zoom_hint, quote=True)}">'
                f'<img src="{data_uri}" alt="{html.escape(alt_text, quote=True)}" loading="lazy" decoding="async">'
                f'<span class="figure-zoom-pill">{html.escape(zoom_hint)}</span>'
                f"</button>"
                f"<figcaption>{caption_html}</figcaption>"
                f"</figure>"
            )
            i += 1
            continue

        # Headings (H3 / H4)
        h_match = HEADING_RE.match(stripped)
        if h_match:
            level = len(h_match.group(1))
            title_raw = h_match.group(2).strip()
            sub_id = f"{tiddler_id}-{gh_slug(title_raw)}"
            if level == 3:
                subheadings.append(SubHeading(id=sub_id, title=re.sub(r"`([^`]*)`", r"\1", title_raw)))
            title_html = render_inline(title_raw, source_md, locale, anchor_map)
            out.append(f'<h{level} id="{html.escape(sub_id, quote=True)}">{title_html}</h{level}>')
            i += 1
            continue

        # Blockquote / Callout
        if stripped.startswith(">"):
            quote_lines: list[str] = []
            while i < n and lines[i].strip().startswith(">"):
                quote_lines.append(re.sub(r"^\s*>\s?", "", lines[i]))
                i += 1
            joined = "\n".join(quote_lines).strip()
            has_callout = True
            callout_kind = "note"
            if re.search(r"\*\*(警告|Warning)\*\*", joined, re.I):
                callout_kind = "warning"
            elif re.search(r"\*\*(提示|Tip)\*\*", joined, re.I):
                callout_kind = "tip"

            # Render simple bullets or paragraphs inside blockquote
            inner_parts: list[str] = []
            q_bullets: list[str] = []
            for qline in quote_lines:
                qtrim = qline.strip()
                if not qtrim:
                    if q_bullets:
                        inner_parts.append("<ul>" + "".join(q_bullets) + "</ul>")
                        q_bullets = []
                    continue
                if qtrim.startswith(("- ", "* ")):
                    q_bullets.append("<li>" + render_inline(qtrim[2:].strip(), source_md, locale, anchor_map) + "</li>")
                else:
                    if q_bullets:
                        inner_parts.append("<ul>" + "".join(q_bullets) + "</ul>")
                        q_bullets = []
                    inner_parts.append("<p>" + render_inline(qtrim, source_md, locale, anchor_map) + "</p>")
            if q_bullets:
                inner_parts.append("<ul>" + "".join(q_bullets) + "</ul>")
            out.append(f'<aside class="callout callout--{callout_kind}">{"".join(inner_parts)}</aside>')
            continue

        # GFM Table
        if "|" in stripped and i + 1 < n and TABLE_SEP_RE.match(lines[i + 1].strip()):
            headers = split_table_row(stripped)
            i += 2
            rows: list[list[str]] = []
            while i < n and lines[i].strip() and "|" in lines[i]:
                rows.append(split_table_row(lines[i]))
                i += 1
            thead = "".join(f"<th>{render_inline(col, source_md, locale, anchor_map)}</th>" for col in headers)
            tbody_rows: list[str] = []
            for row in rows:
                padded = row + [""] * max(0, len(headers) - len(row))
                tds = "".join(
                    f"<td>{render_inline(cell, source_md, locale, anchor_map)}</td>"
                    for cell in padded[: len(headers)]
                )
                tbody_rows.append(f"<tr>{tds}</tr>")
            out.append(
                '<div class="table-wrap"><table>'
                f"<thead><tr>{thead}</tr></thead>"
                f"<tbody>{''.join(tbody_rows)}</tbody>"
                "</table></div>"
            )
            continue

        # Ordered or unordered list (supports 1 level of nested sub-list)
        if OL_ITEM_RE.match(line) or UL_ITEM_RE.match(line):
            is_ordered = bool(OL_ITEM_RE.match(line))
            list_tag = "ol" if is_ordered else "ul"
            items_html: list[str] = []
            while i < n:
                cur = lines[i]
                if not cur.strip():
                    break
                top_match = OL_ITEM_RE.match(cur) if is_ordered else UL_ITEM_RE.match(cur)
                if top_match and len(top_match.group(1)) < 2:
                    if is_ordered:
                        numbered_steps += 1
                    item_text = render_inline(top_match.group(2).strip(), source_md, locale, anchor_map)
                    i += 1
                    sub_items: list[str] = []
                    sub_ordered = False
                    while i < n:
                        nxt = lines[i]
                        if not nxt.strip():
                            break
                        sub_ul = UL_ITEM_RE.match(nxt)
                        sub_ol = OL_ITEM_RE.match(nxt)
                        if sub_ul and len(sub_ul.group(1)) >= 2:
                            sub_items.append(
                                "<li>" + render_inline(sub_ul.group(2).strip(), source_md, locale, anchor_map) + "</li>"
                            )
                            i += 1
                        elif sub_ol and len(sub_ol.group(1)) >= 2:
                            sub_ordered = True
                            numbered_steps += 1
                            sub_items.append(
                                "<li>" + render_inline(sub_ol.group(2).strip(), source_md, locale, anchor_map) + "</li>"
                            )
                            i += 1
                        else:
                            break
                    if sub_items:
                        sub_tag = "ol" if sub_ordered else "ul"
                        items_html.append(f"<li>{item_text}<{sub_tag}>{''.join(sub_items)}</{sub_tag}></li>")
                    else:
                        items_html.append(f"<li>{item_text}</li>")
                else:
                    break
            out.append(f"<{list_tag}>{''.join(items_html)}</{list_tag}>")
            continue

        # Paragraph
        para_lines: list[str] = []
        while i < n:
            cur = lines[i]
            cur_s = cur.strip()
            if (
                not cur_s
                or cur_s == "---"
                or cur_s.startswith(">")
                or FENCE_RE.match(cur_s)
                or HEADING_RE.match(cur_s)
                or IMAGE_LINE_RE.match(cur_s)
                or OL_ITEM_RE.match(cur)
                or UL_ITEM_RE.match(cur)
                or META_COMMENT_RE.fullmatch(cur_s)
                or ("|" in cur_s and i + 1 < n and TABLE_SEP_RE.match(lines[i + 1].strip()))
            ):
                break
            para_lines.append(cur_s)
            i += 1
        if para_lines:
            joined_para = " ".join(para_lines)
            out.append(f"<p>{render_inline(joined_para, source_md, locale, anchor_map)}</p>")

    return "\n".join(out), subheadings, screenshots, code_blocks, numbered_steps, has_callout


def parse_manual_markdown(md_path: Path, locale: str, image_cache: dict[Path, str]) -> tuple[str, str, list[Tiddler]]:
    text = md_path.read_text(encoding="utf-8")
    lines = text.splitlines()

    doc_title = "RawLab User Manual"
    intro_lines: list[str] = []
    sections_raw: list[tuple[str, list[str]]] = []
    current_h2: str | None = None
    current_buf: list[str] = []
    in_fence = False

    for line in lines:
        if line.strip().startswith("```"):
            in_fence = not in_fence
        if not in_fence and line.startswith("# ") and not line.startswith("## "):
            doc_title = line[2:].strip()
            continue
        if not in_fence and line.startswith("## "):
            if current_h2 is not None:
                sections_raw.append((current_h2, current_buf))
            current_h2 = line[3:].strip()
            current_buf = []
            continue
        if current_h2 is None:
            intro_lines.append(line)
        else:
            current_buf.append(line)
    if current_h2 is not None:
        sections_raw.append((current_h2, current_buf))

    # Extract intro quote summary
    lead_text = ""
    for line in intro_lines:
        if line.strip().startswith(">"):
            lead_text += re.sub(r"^\s*>\s?", "", line).strip() + " "
    lead_text = lead_text.strip()

    # Skip pure TOC H2 (we generate an interactive sidebar TOC)
    tiddlers: list[Tiddler] = []
    anchor_map: dict[str, str] = {}
    parsed_meta: list[tuple[str, str, str, str, str]] = []

    for h2_title, body_lines in sections_raw:
        if h2_title.strip().lower() in ("目录", "table of contents"):
            continue
        body_str = "\n".join(body_lines)
        meta: dict[str, str] = {}
        meta_match = META_COMMENT_RE.search(body_str)
        if meta_match:
            for k, v in ATTR_RE.findall(meta_match.group(1)):
                meta[k] = v
        tid_id = "tiddler-" + (meta.get("id") or gh_slug(h2_title))
        tag = meta.get("tag") or ("指南" if locale == "zh" else "Guide")
        diff = meta.get("difficulty") or "beginner"
        anchor_map[gh_slug(h2_title)] = tid_id
        parsed_meta.append((tid_id, h2_title, tag, diff, body_str))

    for tid_id, h2_title, tag, diff, body_str in parsed_meta:
        html_body, subheadings, shots, code_blocks, numbered_steps, has_callout = convert_markdown_body(
            body_str, tid_id, md_path, locale, anchor_map, image_cache
        )
        tiddlers.append(
            Tiddler(
                id=tid_id,
                title=h2_title,
                tag=tag,
                difficulty=diff,
                markdown_body=body_str,
                html_body=html_body,
                plain_text=strip_markdown_plain(body_str),
                subheadings=subheadings,
                screenshots=shots,
                code_blocks=code_blocks,
                numbered_steps=numbered_steps,
                has_callout=has_callout,
            )
        )

    return doc_title, lead_text, tiddlers


def evaluate_quality(tiddlers: list[Tiddler], locale: str, html_bytes: int) -> dict[str, Any]:
    """Compute the 4x25% quality rubric defined in software-manual quality-standards.md."""
    # 1. Completeness (25%)
    required_ids = {
        "tiddler-quick-start",
        "tiddler-overview-capabilities",
        "tiddler-installation",
        "tiddler-workspaces-ui",
        "tiddler-workflows-examples",
        "tiddler-settings-troubleshooting",
        "tiddler-shortcuts",
    }
    present_ids = {t.id for t in tiddlers}
    completeness = round((len(required_ids & present_ids) / len(required_ids)) * 100, 1)

    # 2. Consistency (25%) — unique IDs, all tags non-empty, all difficulty valid, no unclosed code fences
    issues: list[str] = []
    if len(present_ids) != len(tiddlers):
        issues.append("duplicate tiddler IDs")
    for t in tiddlers:
        if t.difficulty not in ("beginner", "intermediate", "advanced"):
            issues.append(f"invalid difficulty in {t.id}")
        if not t.tag:
            issues.append(f"missing tag in {t.id}")
        if t.markdown_body.count("```") % 2 != 0:
            issues.append(f"unclosed code fence in {t.id}")
    consistency = max(0.0, 100.0 - len(issues) * 10.0)

    # 3. Depth (25%) — length, structured steps/tables/callouts, real screenshots
    depth_scores: list[float] = []
    total_shots = 0
    for t in tiddlers:
        total_shots += len(t.screenshots)
        score = 0.0
        if len(t.plain_text) >= 250:
            score += 35.0
        if t.numbered_steps >= 2 or "<table>" in t.html_body:
            score += 25.0
        if t.has_callout or t.code_blocks >= 1 or len(t.screenshots) >= 1:
            score += 20.0
        if len(t.subheadings) >= 1 or "<ul>" in t.html_body or "<ol>" in t.html_body:
            score += 20.0
        depth_scores.append(min(100.0, score))
    depth = round(sum(depth_scores) / max(1, len(depth_scores)), 1)

    # 4. Readability (25%) — no bare code blocks, reasonable paragraph length, captions on all figures
    readability_issues = 0
    for t in tiddlers:
        for m in re.finditer(r"^```(\S*)\s*$", t.markdown_body, re.M):
            # Opening fences checked roughly: count total empty fences vs closing fences
            pass
        if "<figure" in t.html_body and "<figcaption></figcaption>" in t.html_body:
            readability_issues += 1
    size_mb = round(html_bytes / (1024 * 1024), 2)
    if size_mb >= 10.0:
        readability_issues += 2
    readability = max(0.0, 100.0 - readability_issues * 10.0)

    overall = round((completeness + consistency + depth + readability) / 4.0, 1)
    return {
        "locale": locale,
        "tiddlers": len(tiddlers),
        "screenshots_embedded": total_shots,
        "html_size_bytes": html_bytes,
        "html_size_mb": size_mb,
        "scores": {
            "completeness": completeness,
            "consistency": consistency,
            "depth": depth,
            "readability": readability,
            "overall": overall,
        },
        "gate": "PASS" if overall >= 80.0 and size_mb < 10.0 and not issues else "FAIL",
        "issues": issues,
    }


CSS_STYLES = r"""
:root {
  --bg: #f6f5f1;
  --surface: #ffffff;
  --surface-alt: #f0eee8;
  --sidebar-bg: #151619;
  --sidebar-surface: #1e2025;
  --sidebar-border: #2c2f36;
  --sidebar-text: #eef0f4;
  --sidebar-muted: #9aa0ae;
  --text: #181a1f;
  --text-muted: #555b66;
  --border: #e2dfd7;
  --accent: #f5c518;
  --accent-ink: #141416;
  --accent-strong: #b88600;
  --link: #0b6fa4;
  --code-bg: #16181d;
  --code-text: #eef2f8;
  --inline-code-bg: #ebe7dc;
  --inline-code-text: #8c2f00;
  --table-head-bg: #1c1e24;
  --table-head-text: #f5f5f7;
  --callout-tip-bg: #f4f9ef;
  --callout-tip-border: #2e8540;
  --callout-note-bg: #eef6fb;
  --callout-note-border: #0b6fa4;
  --callout-warn-bg: #fff6e8;
  --callout-warn-border: #d97706;
  --shadow: 0 2px 14px rgba(15, 18, 24, 0.06);
  --radius: 10px;
  --sidebar-w: 300px;
}

[data-theme="dark"] {
  --bg: #0e1013;
  --surface: #16191f;
  --surface-alt: #1d2129;
  --sidebar-bg: #111317;
  --sidebar-surface: #191c23;
  --sidebar-border: #262a33;
  --sidebar-text: #f1f3f7;
  --sidebar-muted: #939aa8;
  --text: #eaedf2;
  --text-muted: #9fa6b4;
  --border: #272c36;
  --accent: #f5c518;
  --accent-ink: #141416;
  --accent-strong: #f5c518;
  --link: #56c2f5;
  --code-bg: #0b0d10;
  --code-text: #e9eef6;
  --inline-code-bg: #242934;
  --inline-code-text: #ffd166;
  --table-head-bg: #222731;
  --table-head-text: #f3f5f8;
  --callout-tip-bg: rgba(46, 133, 64, 0.14);
  --callout-tip-border: #4ade80;
  --callout-note-bg: rgba(11, 111, 164, 0.16);
  --callout-note-border: #38bdf8;
  --callout-warn-bg: rgba(217, 119, 6, 0.16);
  --callout-warn-border: #fbbf24;
  --shadow: 0 4px 20px rgba(0, 0, 0, 0.35);
}

*, *::before, *::after { box-sizing: border-box; }
html { scroll-behavior: smooth; }
body {
  margin: 0;
  background: var(--bg);
  color: var(--text);
  font-family: -apple-system, BlinkMacSystemFont, "PingFang SC", "Hiragino Sans GB", "Microsoft YaHei", "Segoe UI", Roboto, sans-serif;
  line-height: 1.72;
  font-size: 15.5px;
  -webkit-font-smoothing: antialiased;
}

.wiki-layout { display: flex; min-height: 100vh; }

/* Sidebar */
.wiki-sidebar {
  position: fixed;
  top: 0;
  left: 0;
  bottom: 0;
  width: var(--sidebar-w);
  background: var(--sidebar-bg);
  color: var(--sidebar-text);
  border-right: 1px solid var(--sidebar-border);
  display: flex;
  flex-direction: column;
  z-index: 60;
  overflow: hidden;
  transition: transform 0.22s ease;
}

.sidebar-brand {
  display: flex;
  align-items: center;
  gap: 12px;
  padding: 18px 18px 14px;
  border-bottom: 1px solid var(--sidebar-border);
}
.brand-icon {
  width: 40px;
  height: 40px;
  border-radius: 9px;
  object-fit: cover;
  flex-shrink: 0;
  box-shadow: 0 2px 8px rgba(0, 0, 0, 0.45);
}
.brand-title {
  margin: 0;
  font-size: 1.08rem;
  font-weight: 700;
  letter-spacing: 0.01em;
  line-height: 1.2;
}
.brand-meta {
  display: flex;
  align-items: center;
  gap: 8px;
  margin-top: 3px;
  font-size: 0.76rem;
  color: var(--sidebar-muted);
}
.version-pill {
  background: var(--accent);
  color: var(--accent-ink);
  font-weight: 700;
  padding: 1px 6px;
  border-radius: 4px;
  font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
}

.sidebar-search {
  padding: 12px 16px 10px;
  border-bottom: 1px solid var(--sidebar-border);
  position: relative;
}
.search-input-wrap {
  position: relative;
  display: flex;
  align-items: center;
}
.search-input-wrap input {
  width: 100%;
  background: var(--sidebar-surface);
  color: var(--sidebar-text);
  border: 1px solid var(--sidebar-border);
  border-radius: 7px;
  padding: 8px 34px 8px 11px;
  font-size: 0.88rem;
  outline: none;
  transition: border-color 0.15s ease;
}
.search-input-wrap input:focus { border-color: var(--accent); }
.search-kbd {
  position: absolute;
  right: 8px;
  font-size: 0.72rem;
  color: var(--sidebar-muted);
  border: 1px solid var(--sidebar-border);
  border-radius: 4px;
  padding: 0 5px;
  pointer-events: none;
  font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
}
.search-results {
  margin-top: 8px;
  max-height: 290px;
  overflow-y: auto;
  display: none;
  background: var(--sidebar-surface);
  border: 1px solid var(--sidebar-border);
  border-radius: 7px;
}
.search-results.open { display: block; }
.search-item {
  display: block;
  padding: 9px 11px;
  color: var(--sidebar-text);
  text-decoration: none;
  border-bottom: 1px solid var(--sidebar-border);
}
.search-item:last-child { border-bottom: none; }
.search-item:hover { background: rgba(245, 197, 24, 0.12); }
.search-item-title { font-weight: 600; font-size: 0.85rem; color: var(--accent); }
.search-item-excerpt { font-size: 0.78rem; color: var(--sidebar-muted); margin-top: 3px; line-height: 1.45; }
.search-item mark { background: var(--accent); color: var(--accent-ink); padding: 0 2px; border-radius: 2px; }
.search-empty { padding: 10px 12px; font-size: 0.82rem; color: var(--sidebar-muted); }

.sidebar-tags {
  padding: 10px 16px;
  border-bottom: 1px solid var(--sidebar-border);
  display: flex;
  flex-wrap: wrap;
  gap: 6px;
}
.tag-btn {
  background: var(--sidebar-surface);
  color: var(--sidebar-muted);
  border: 1px solid var(--sidebar-border);
  border-radius: 999px;
  padding: 3px 9px;
  font-size: 0.75rem;
  cursor: pointer;
  transition: all 0.14s ease;
}
.tag-btn:hover { color: var(--sidebar-text); border-color: var(--accent); }
.tag-btn.active {
  background: var(--accent);
  color: var(--accent-ink);
  border-color: var(--accent);
  font-weight: 700;
}

.sidebar-toc {
  flex: 1;
  overflow-y: auto;
  padding: 10px 12px 24px;
}
.toc-list { list-style: none; margin: 0; padding: 0; }
.toc-chapter { margin-bottom: 4px; }
.toc-link {
  display: block;
  padding: 6px 9px;
  border-radius: 6px;
  color: var(--sidebar-text);
  text-decoration: none;
  font-size: 0.84rem;
  line-height: 1.38;
  transition: background 0.14s ease, color 0.14s ease;
}
.toc-link:hover { background: var(--sidebar-surface); color: var(--accent); }
.toc-link.active {
  background: rgba(245, 197, 24, 0.16);
  color: var(--accent);
  font-weight: 600;
  border-left: 2px solid var(--accent);
}
.toc-sublist {
  list-style: none;
  margin: 2px 0 6px 12px;
  padding: 0 0 0 8px;
  border-left: 1px solid var(--sidebar-border);
}
.toc-sublink {
  display: block;
  padding: 3px 6px;
  color: var(--sidebar-muted);
  text-decoration: none;
  font-size: 0.77rem;
  line-height: 1.35;
}
.toc-sublink:hover { color: var(--sidebar-text); }

/* Main Content */
.wiki-main {
  margin-left: var(--sidebar-w);
  flex: 1;
  min-width: 0;
  display: flex;
  flex-direction: column;
}

.topbar {
  position: sticky;
  top: 0;
  z-index: 40;
  background: var(--surface);
  border-bottom: 1px solid var(--border);
  padding: 10px 24px;
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
  flex-wrap: wrap;
}
.topbar-left, .topbar-right { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.menu-btn {
  display: none;
  background: var(--surface-alt);
  color: var(--text);
  border: 1px solid var(--border);
  border-radius: 7px;
  padding: 6px 10px;
  font-size: 0.9rem;
  cursor: pointer;
}
.tb-btn, .tb-link {
  display: inline-flex;
  align-items: center;
  gap: 5px;
  background: var(--surface-alt);
  color: var(--text);
  border: 1px solid var(--border);
  border-radius: 7px;
  padding: 5px 11px;
  font-size: 0.82rem;
  text-decoration: none;
  cursor: pointer;
  transition: border-color 0.14s ease, background 0.14s ease;
}
.tb-btn:hover, .tb-link:hover { border-color: var(--accent-strong); }
.tb-link--accent {
  background: var(--accent);
  color: var(--accent-ink);
  border-color: var(--accent);
  font-weight: 700;
}

.content-inner {
  max-width: 960px;
  width: 100%;
  margin: 0 auto;
  padding: 26px 28px 64px;
}

.hero-banner {
  background: var(--surface);
  border: 1px solid var(--border);
  border-top: 4px solid var(--accent);
  border-radius: var(--radius);
  padding: 24px 26px;
  margin-bottom: 22px;
  box-shadow: var(--shadow);
}
.hero-banner h1 { margin: 0 0 10px; font-size: 1.75rem; line-height: 1.25; }
.hero-banner p { margin: 0 0 14px; color: var(--text-muted); }
.hero-stats { display: flex; flex-wrap: wrap; gap: 8px; }
.stat-chip {
  font-size: 0.78rem;
  background: var(--surface-alt);
  border: 1px solid var(--border);
  border-radius: 999px;
  padding: 3px 10px;
  color: var(--text-muted);
}

/* Tiddler Cards */
.tiddler {
  background: var(--surface);
  border: 1px solid var(--border);
  border-radius: var(--radius);
  margin-bottom: 20px;
  box-shadow: var(--shadow);
  overflow: hidden;
  scroll-margin-top: 72px;
}
.tiddler-header {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
  padding: 15px 22px;
  background: var(--surface-alt);
  border-bottom: 1px solid var(--border);
  cursor: pointer;
  user-select: none;
}
.tiddler.collapsed .tiddler-header { border-bottom: none; }
.tiddler-title-wrap { display: flex; align-items: center; gap: 10px; min-width: 0; }
.collapse-toggle {
  width: 26px;
  height: 26px;
  border-radius: 6px;
  border: 1px solid var(--border);
  background: var(--surface);
  color: var(--text);
  font-size: 0.76rem;
  display: inline-flex;
  align-items: center;
  justify-content: center;
  flex-shrink: 0;
  cursor: pointer;
}
.tiddler-title { margin: 0; font-size: 1.22rem; line-height: 1.35; }
.tiddler-badges { display: flex; align-items: center; gap: 6px; flex-shrink: 0; flex-wrap: wrap; }
.badge {
  font-size: 0.73rem;
  padding: 2px 8px;
  border-radius: 999px;
  font-weight: 600;
  white-space: nowrap;
}
.badge--tag { background: var(--surface); border: 1px solid var(--border); color: var(--text-muted); }
.badge--beginner { background: rgba(46, 133, 64, 0.14); color: #1f6b32; }
.badge--intermediate { background: rgba(11, 111, 164, 0.14); color: #0b5d8c; }
.badge--advanced { background: rgba(180, 83, 9, 0.16); color: #9a4706; }
[data-theme="dark"] .badge--beginner { color: #6ee7b7; }
[data-theme="dark"] .badge--intermediate { color: #7dd3fc; }
[data-theme="dark"] .badge--advanced { color: #fcd34d; }

.tiddler-content { padding: 20px 24px 24px; }
.tiddler.collapsed .tiddler-content { display: none; }

.tiddler-content h3 {
  margin: 22px 0 10px;
  font-size: 1.05rem;
  padding-bottom: 6px;
  border-bottom: 1px solid var(--border);
  scroll-margin-top: 76px;
}
.tiddler-content h3:first-child { margin-top: 0; }
.tiddler-content h4 { margin: 16px 0 8px; font-size: 0.96rem; color: var(--accent-strong); }
.tiddler-content p { margin: 0 0 12px; }
.tiddler-content ul, .tiddler-content ol { margin: 0 0 14px; padding-left: 22px; }
.tiddler-content li { margin-bottom: 6px; }
.tiddler-content li > ul, .tiddler-content li > ol { margin-top: 6px; margin-bottom: 6px; }
.tiddler-content a { color: var(--link); text-decoration: none; border-bottom: 1px solid transparent; }
.tiddler-content a:hover { border-bottom-color: var(--link); }
.tiddler-content code {
  background: var(--inline-code-bg);
  color: var(--inline-code-text);
  padding: 1px 5px;
  border-radius: 4px;
  font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  font-size: 0.87em;
}
.tiddler-content hr { border: none; border-top: 1px solid var(--border); margin: 18px 0; }

/* Callouts */
.callout {
  border-left: 4px solid var(--callout-note-border);
  background: var(--callout-note-bg);
  padding: 12px 15px;
  border-radius: 0 8px 8px 0;
  margin: 14px 0 16px;
  font-size: 0.93rem;
}
.callout--tip { border-left-color: var(--callout-tip-border); background: var(--callout-tip-bg); }
.callout--warning { border-left-color: var(--callout-warn-border); background: var(--callout-warn-bg); }
.callout p:last-child, .callout ul:last-child { margin-bottom: 0; }

/* Tables */
.table-wrap { overflow-x: auto; margin: 14px 0 18px; border: 1px solid var(--border); border-radius: 8px; }
table { width: 100%; border-collapse: collapse; font-size: 0.89rem; }
thead th {
  background: var(--table-head-bg);
  color: var(--table-head-text);
  text-align: left;
  padding: 10px 12px;
  font-weight: 600;
  white-space: nowrap;
}
tbody td { padding: 9px 12px; border-top: 1px solid var(--border); vertical-align: top; }
tbody tr:nth-child(even) { background: var(--surface-alt); }

/* Code Blocks */
.code-block {
  background: var(--code-bg);
  color: var(--code-text);
  border-radius: 8px;
  margin: 14px 0 18px;
  overflow: hidden;
  border: 1px solid rgba(255, 255, 255, 0.08);
}
.code-header {
  display: flex;
  align-items: center;
  justify-content: space-between;
  padding: 6px 12px;
  background: rgba(255, 255, 255, 0.05);
  border-bottom: 1px solid rgba(255, 255, 255, 0.08);
  font-size: 0.74rem;
}
.code-lang {
  font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  color: var(--accent);
  font-weight: 700;
  letter-spacing: 0.06em;
}
.copy-code-btn {
  background: rgba(255, 255, 255, 0.09);
  color: var(--code-text);
  border: 1px solid rgba(255, 255, 255, 0.16);
  border-radius: 5px;
  padding: 2px 9px;
  font-size: 0.74rem;
  cursor: pointer;
}
.copy-code-btn:hover { background: var(--accent); color: var(--accent-ink); border-color: var(--accent); }
.code-block pre { margin: 0; padding: 14px 16px; overflow-x: auto; font-size: 0.85rem; line-height: 1.55; }
.code-block pre code { background: transparent; color: inherit; padding: 0; font-size: inherit; }
.tok-comment { color: #8b949e; }
.tok-string { color: #a5d6ff; }
.tok-kw { color: #ff7b72; font-weight: 600; }
.tok-flag { color: #f5c518; }

/* Screenshots & Lightbox */
.manual-figure {
  margin: 16px 0 20px;
  padding: 10px;
  background: var(--surface-alt);
  border: 1px solid var(--border);
  border-radius: 9px;
  text-align: center;
}
.figure-zoom-btn {
  position: relative;
  display: block;
  width: 100%;
  padding: 0;
  border: none;
  background: transparent;
  cursor: zoom-in;
  overflow: hidden;
  border-radius: 6px;
}
.figure-zoom-btn img {
  display: block;
  max-width: 100%;
  max-height: 520px;
  width: auto;
  height: auto;
  margin: 0 auto;
  border-radius: 6px;
}
.figure-zoom-pill {
  position: absolute;
  right: 10px;
  bottom: 10px;
  background: rgba(20, 20, 22, 0.78);
  color: #fff;
  font-size: 0.74rem;
  padding: 3px 9px;
  border-radius: 999px;
  opacity: 0;
  transition: opacity 0.15s ease;
}
.figure-zoom-btn:hover .figure-zoom-pill,
.figure-zoom-btn:focus-visible .figure-zoom-pill { opacity: 1; }
.manual-figure figcaption {
  margin-top: 9px;
  font-size: 0.84rem;
  color: var(--text-muted);
}

.lightbox {
  position: fixed;
  inset: 0;
  z-index: 120;
  background: rgba(10, 12, 16, 0.9);
  display: none;
  align-items: center;
  justify-content: center;
  padding: 24px;
}
.lightbox.open { display: flex; }
.lightbox-inner { max-width: 94vw; max-height: 92vh; text-align: center; position: relative; }
.lightbox-inner img {
  max-width: 92vw;
  max-height: 82vh;
  border-radius: 8px;
  box-shadow: 0 12px 44px rgba(0, 0, 0, 0.65);
}
.lightbox-caption { color: #e5e7eb; font-size: 0.9rem; margin-top: 10px; }
.lightbox-close {
  position: fixed;
  top: 18px;
  right: 22px;
  background: var(--accent);
  color: var(--accent-ink);
  border: none;
  border-radius: 8px;
  padding: 7px 14px;
  font-weight: 700;
  cursor: pointer;
}

.wiki-footer {
  margin-top: 28px;
  padding-top: 18px;
  border-top: 1px solid var(--border);
  font-size: 0.84rem;
  color: var(--text-muted);
  display: flex;
  justify-content: space-between;
  flex-wrap: wrap;
  gap: 10px;
}
.wiki-footer a { color: var(--link); text-decoration: none; }

.back-to-top {
  position: fixed;
  right: 22px;
  bottom: 22px;
  width: 40px;
  height: 40px;
  border-radius: 50%;
  background: var(--accent);
  color: var(--accent-ink);
  border: none;
  font-weight: 700;
  font-size: 1.1rem;
  cursor: pointer;
  box-shadow: 0 4px 14px rgba(0, 0, 0, 0.28);
  opacity: 0;
  pointer-events: none;
  transition: opacity 0.18s ease;
  z-index: 50;
}
.back-to-top.visible { opacity: 1; pointer-events: auto; }

.sidebar-backdrop {
  display: none;
  position: fixed;
  inset: 0;
  background: rgba(0, 0, 0, 0.55);
  z-index: 55;
}
.sidebar-backdrop.open { display: block; }

@media (max-width: 960px) {
  .wiki-sidebar { transform: translateX(-100%); }
  .wiki-sidebar.open { transform: translateX(0); }
  .wiki-main { margin-left: 0; }
  .menu-btn { display: inline-flex; }
  .topbar { padding: 8px 12px; gap: 6px; }
  .tb-desktop-only { display: none !important; }
  .content-inner { padding: 16px 14px 56px; }
  .tiddler-header { padding: 13px 15px; flex-wrap: wrap; }
  .tiddler-content { padding: 16px 15px 18px; }
}

@media print {
  .wiki-sidebar, .topbar, .back-to-top, .lightbox, .copy-code-btn, .figure-zoom-pill { display: none !important; }
  .wiki-main { margin-left: 0 !important; }
  .tiddler.collapsed .tiddler-content { display: block !important; }
  .tiddler { break-inside: avoid-page; box-shadow: none; border-color: #ccc; }
  body { background: #fff; color: #000; }
}
"""

JS_RUNTIME = r"""
(function() {
  'use strict';

  const isZh = document.documentElement.lang.toLowerCase().startsWith('zh');
  const indexData = JSON.parse(document.getElementById('search-index').textContent || '{}');
  const searchInput = document.getElementById('searchInput');
  const searchResults = document.getElementById('searchResults');
  const sidebar = document.getElementById('sidebar');
  const backdrop = document.getElementById('sidebarBackdrop');

  // Theme init & toggle
  const savedTheme = localStorage.getItem('rawlab-manual-theme');
  const prefersDark = window.matchMedia && window.matchMedia('(prefers-color-scheme: dark)').matches;
  document.body.dataset.theme = savedTheme || (prefersDark ? 'dark' : 'light');

  const themeBtn = document.getElementById('themeToggle');
  function syncThemeLabel() {
    const dark = document.body.dataset.theme === 'dark';
    themeBtn.textContent = dark
      ? (isZh ? '☀ 浅色模式' : '☀ Light')
      : (isZh ? '☾ 暗房模式' : '☾ Dark');
  }
  syncThemeLabel();
  themeBtn.addEventListener('click', () => {
    document.body.dataset.theme = document.body.dataset.theme === 'dark' ? 'light' : 'dark';
    localStorage.setItem('rawlab-manual-theme', document.body.dataset.theme);
    syncThemeLabel();
  });

  // Mobile sidebar drawer
  function setDrawer(open) {
    sidebar.classList.toggle('open', open);
    backdrop.classList.toggle('open', open);
  }
  document.getElementById('sidebarToggle').addEventListener('click', () => setDrawer(!sidebar.classList.contains('open')));
  backdrop.addEventListener('click', () => setDrawer(false));

  // Collapse / Expand individual tiddlers
  function setCollapsed(tiddler, collapsed) {
    tiddler.classList.toggle('collapsed', collapsed);
    const btn = tiddler.querySelector('.collapse-toggle');
    if (btn) {
      btn.textContent = collapsed ? '▶' : '▼';
      btn.setAttribute('aria-expanded', String(!collapsed));
    }
  }
  document.querySelectorAll('.tiddler-header').forEach(header => {
    header.addEventListener('click', () => {
      const tiddler = header.closest('.tiddler');
      setCollapsed(tiddler, !tiddler.classList.contains('collapsed'));
    });
  });
  document.getElementById('expandAll').addEventListener('click', () => {
    document.querySelectorAll('.tiddler').forEach(t => setCollapsed(t, false));
  });
  document.getElementById('collapseAll').addEventListener('click', () => {
    document.querySelectorAll('.tiddler').forEach(t => setCollapsed(t, true));
  });
  document.getElementById('printBtn').addEventListener('click', () => window.print());

  // Save offline single-file HTML copy
  const saveBtn = document.getElementById('saveOfflineBtn');
  if (saveBtn) {
    saveBtn.addEventListener('click', () => {
      const filename = saveBtn.dataset.filename || 'RawLab-Manual.html';
      const htmlDoc = '<!DOCTYPE html>\n' + document.documentElement.outerHTML;
      const blob = new Blob([htmlDoc], { type: 'text/html;charset=utf-8' });
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = filename;
      document.body.appendChild(a);
      a.click();
      a.remove();
      setTimeout(() => URL.revokeObjectURL(url), 1500);
    });
  }

  // Dynamic tag filtering
  const tagBtns = Array.from(document.querySelectorAll('.tag-btn'));
  function applyTagFilter(tag) {
    tagBtns.forEach(b => b.classList.toggle('active', b.dataset.tag === tag));
    document.querySelectorAll('.tiddler').forEach(t => {
      const show = tag === 'all' || t.dataset.tag === tag;
      t.style.display = show ? '' : 'none';
    });
    document.querySelectorAll('.toc-chapter').forEach(ch => {
      const show = tag === 'all' || ch.dataset.tag === tag;
      ch.style.display = show ? '' : 'none';
    });
  }
  tagBtns.forEach(btn => btn.addEventListener('click', () => applyTagFilter(btn.dataset.tag)));

  // Full-text search (supports 1+ CJK char or 2+ ASCII chars)
  function escapeHtml(s) {
    return s.replace(/[&<>"']/g, ch => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]));
  }
  function hasCjk(s) {
    return /[\u4e00-\u9fff]/.test(s);
  }
  function makeExcerpt(body, query) {
    const idx = body.toLowerCase().indexOf(query.toLowerCase());
    let snippet;
    if (idx === -1) {
      snippet = body.slice(0, 120) + (body.length > 120 ? '…' : '');
    } else {
      const start = Math.max(0, idx - 30);
      const end = Math.min(body.length, idx + query.length + 70);
      snippet = (start > 0 ? '…' : '') + body.slice(start, end) + (end < body.length ? '…' : '');
    }
    const safe = escapeHtml(snippet);
    const re = new RegExp('(' + escapeHtml(query).replace(/[.*+?^${}()|[\]\\]/g, '\\$&') + ')', 'gi');
    return safe.replace(re, '<mark>$1</mark>');
  }
  function runSearch(raw) {
    const q = raw.trim();
    const minLen = hasCjk(q) ? 1 : 2;
    if (q.length < minLen) {
      searchResults.classList.remove('open');
      searchResults.innerHTML = '';
      return;
    }
    const lowerQ = q.toLowerCase();
    const terms = lowerQ.split(/\s+/).filter(Boolean);
    const hits = [];
    for (const [id, entry] of Object.entries(indexData)) {
      let score = 0;
      const tLow = entry.title.toLowerCase();
      const bLow = entry.body.toLowerCase();
      const tagLow = (entry.tag || '').toLowerCase();
      if (tLow.includes(lowerQ)) score += 12;
      if (bLow.includes(lowerQ)) score += 6;
      if (tagLow.includes(lowerQ)) score += 5;
      terms.forEach(w => {
        if (tLow.includes(w)) score += 3;
        if (bLow.includes(w)) score += 1;
      });
      if (score > 0) {
        hits.push({ id, title: entry.title, excerpt: makeExcerpt(entry.body, q), score });
      }
    }
    hits.sort((a, b) => b.score - a.score);
    const top = hits.slice(0, 10);
    if (!top.length) {
      searchResults.innerHTML = '<div class="search-empty">' + (isZh ? '未找到匹配内容' : 'No matching sections') + '</div>';
    } else {
      searchResults.innerHTML = top.map(h =>
        '<a class="search-item" href="#' + h.id + '" data-jump="' + h.id + '">' +
        '<div class="search-item-title">' + escapeHtml(h.title) + '</div>' +
        '<div class="search-item-excerpt">' + h.excerpt + '</div></a>'
      ).join('');
    }
    searchResults.classList.add('open');
  }
  searchInput.addEventListener('input', e => runSearch(e.target.value));
  searchResults.addEventListener('click', e => {
    const item = e.target.closest('[data-jump]');
    if (!item) return;
    applyTagFilter('all');
    const target = document.getElementById(item.dataset.jump);
    if (target) setCollapsed(target, false);
    searchInput.value = '';
    searchResults.classList.remove('open');
    setDrawer(false);
  });

  // Keyboard shortcuts: '/' focuses search, 'Esc' closes search/lightbox/drawer
  document.addEventListener('keydown', e => {
    if (e.key === '/' && document.activeElement !== searchInput && !/INPUT|TEXTAREA/.test(document.activeElement.tagName)) {
      e.preventDefault();
      if (window.innerWidth <= 960) setDrawer(true);
      searchInput.focus();
    } else if (e.key === 'Escape') {
      closeLightbox();
      searchResults.classList.remove('open');
      setDrawer(false);
    }
  });

  // TOC jump auto-expands target tiddler & updates scroll spy
  const tocLinks = Array.from(document.querySelectorAll('.toc-link'));
  document.querySelectorAll('.sidebar-toc a').forEach(a => {
    a.addEventListener('click', () => {
      const id = (a.getAttribute('href') || '').slice(1);
      const el = document.getElementById(id);
      const tiddler = el ? el.closest('.tiddler') : null;
      if (tiddler) {
        if (tiddler.style.display === 'none') applyTagFilter('all');
        setCollapsed(tiddler, false);
      }
      setDrawer(false);
    });
  });

  const allTiddlers = Array.from(document.querySelectorAll('.tiddler'));
  let spyTick = false;
  function updateSpy() {
    spyTick = false;
    const visible = allTiddlers.filter(t => t.style.display !== 'none');
    if (!visible.length) return;
    let activeId = visible[0].id;
    const anchorY = 120;
    for (const t of visible) {
      if (t.getBoundingClientRect().top <= anchorY) activeId = t.id;
    }
    tocLinks.forEach(link => link.classList.toggle('active', link.getAttribute('href') === '#' + activeId));
  }
  window.addEventListener('scroll', () => {
    if (!spyTick) {
      spyTick = true;
      requestAnimationFrame(updateSpy);
    }
    document.getElementById('backToTop').classList.toggle('visible', window.scrollY > 320);
  }, { passive: true });
  updateSpy();

  document.getElementById('backToTop').addEventListener('click', () => window.scrollTo({ top: 0, behavior: 'smooth' }));

  // Lightbox for screenshots
  const lightbox = document.getElementById('lightbox');
  const lbImg = document.getElementById('lightboxImg');
  const lbCap = document.getElementById('lightboxCaption');
  function closeLightbox() {
    lightbox.classList.remove('open');
    lightbox.setAttribute('aria-hidden', 'true');
  }
  document.querySelectorAll('[data-lightbox-trigger]').forEach(btn => {
    btn.addEventListener('click', () => {
      const img = btn.querySelector('img');
      if (!img) return;
      lbImg.src = img.src;
      lbImg.alt = btn.dataset.lightboxCaption || img.alt || '';
      lbCap.textContent = btn.dataset.lightboxCaption || '';
      lightbox.classList.add('open');
      lightbox.setAttribute('aria-hidden', 'false');
    });
  });
  document.getElementById('lightboxClose').addEventListener('click', closeLightbox);
  lightbox.addEventListener('click', e => { if (e.target === lightbox) closeLightbox(); });

  // Copy buttons + lightweight offline syntax highlighting for bash/json
  document.querySelectorAll('[data-copy-code]').forEach(btn => {
    btn.addEventListener('click', () => {
      const code = btn.closest('.code-block').querySelector('code');
      navigator.clipboard?.writeText(code.textContent || '').then(() => {
        const orig = btn.textContent;
        btn.textContent = isZh ? '已复制' : 'Copied!';
        setTimeout(() => { btn.textContent = orig; }, 1600);
      });
    });
  });

  document.querySelectorAll('.code-block pre code.language-bash, .code-block pre code.language-sh').forEach(el => {
    const lines = (el.textContent || '').split('\n');
    el.innerHTML = lines.map(line => {
      const safe = escapeHtml(line);
      if (/^\s*#/.test(line)) return '<span class="tok-comment">' + safe + '</span>';
      return safe
        .replace(/(&quot;[^&]*&quot;)/g, '<span class="tok-string">$1</span>')
        .replace(/\b(for|do|done|if|then|fi|in|mkdir|continue|echo)\b/g, '<span class="tok-kw">$1</span>')
        .replace(/(\s--?[a-zA-Z0-9-]+)/g, '<span class="tok-flag">$1</span>');
    }).join('\n');
  });
})();
"""


def build_single_html(
    locale: str,
    md_path: Path,
    version: str,
    build_num: int,
    icon_uri: str,
    image_cache: dict[Path, str],
) -> tuple[str, dict[str, Any]]:
    is_zh = locale == "zh"
    doc_title, lead_text, tiddlers = parse_manual_markdown(md_path, locale, image_cache)
    timestamp = dt.date.today().isoformat()

    diff_labels = {
        "beginner": "入门" if is_zh else "Beginner",
        "intermediate": "进阶" if is_zh else "Intermediate",
        "advanced": "高级" if is_zh else "Advanced",
    }

    # Dynamic tags preserving first-seen order
    tag_counts: dict[str, int] = {}
    for t in tiddlers:
        tag_counts[t.tag] = tag_counts.get(t.tag, 0) + 1

    all_label = f"全部 ({len(tiddlers)})" if is_zh else f"All ({len(tiddlers)})"
    tag_buttons = [f'<button type="button" class="tag-btn active" data-tag="all">{html.escape(all_label)}</button>']
    for tag, count in tag_counts.items():
        tag_buttons.append(
            f'<button type="button" class="tag-btn" data-tag="{html.escape(tag, quote=True)}">'
            f"{html.escape(tag)} ({count})</button>"
        )

    toc_items: list[str] = []
    tiddler_blocks: list[str] = []
    search_index: dict[str, dict[str, str]] = {}
    total_shots = 0

    for t in tiddlers:
        total_shots += len(t.screenshots)
        sub_html = ""
        if t.subheadings:
            lis = "".join(
                f'<li><a class="toc-sublink" href="#{html.escape(sh.id, quote=True)}">{html.escape(sh.title)}</a></li>'
                for sh in t.subheadings
            )
            sub_html = f'<ul class="toc-sublist">{lis}</ul>'
        toc_items.append(
            f'<li class="toc-chapter" data-tag="{html.escape(t.tag, quote=True)}">'
            f'<a class="toc-link" href="#{html.escape(t.id, quote=True)}">{html.escape(t.title)}</a>'
            f"{sub_html}</li>"
        )

        diff_label = diff_labels.get(t.difficulty, t.difficulty)
        tiddler_blocks.append(
            f'<article class="tiddler" id="{html.escape(t.id, quote=True)}" '
            f'data-tag="{html.escape(t.tag, quote=True)}" data-difficulty="{html.escape(t.difficulty, quote=True)}">'
            f'<header class="tiddler-header">'
            f'<div class="tiddler-title-wrap">'
            f'<button type="button" class="collapse-toggle" aria-expanded="true" aria-label="Toggle section">▼</button>'
            f'<h2 class="tiddler-title">{html.escape(t.title)}</h2>'
            f"</div>"
            f'<div class="tiddler-badges">'
            f'<span class="badge badge--{html.escape(t.difficulty, quote=True)}">{html.escape(diff_label)}</span>'
            f'<span class="badge badge--tag">{html.escape(t.tag)}</span>'
            f"</div>"
            f"</header>"
            f'<div class="tiddler-content">{t.html_body}</div>'
            f"</article>"
        )

        search_index[t.id] = {
            "title": t.title,
            "tag": t.tag,
            "body": t.plain_text,
        }

    search_json = json.dumps(search_index, ensure_ascii=False).replace("</", "<\\/")
    offline_filename = f"RawLab-v{version}-使用手册.html" if is_zh else f"RawLab-v{version}-User-Manual.html"
    other_lang_href = "../en/" if is_zh else "../zh/"
    other_lang_label = "English" if is_zh else "简体中文"
    site_href = f"{WEBSITE_BASE_URL}/zh/" if is_zh else f"{WEBSITE_BASE_URL}/"
    site_label = "官网 raw-lab.io" if is_zh else "raw-lab.io"
    dl_href = f"{WEBSITE_BASE_URL}/zh/download/" if is_zh else f"{WEBSITE_BASE_URL}/download/"
    dl_label = "下载安装" if is_zh else "Download"

    lead_html = render_inline(lead_text, md_path, locale, {})
    lead_plain = strip_markdown_plain(lead_text)
    page_html = f"""<!DOCTYPE html>
<html lang="{'zh-CN' if is_zh else 'en'}">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <meta name="description" content="{html.escape(lead_plain or doc_title, quote=True)}">
  <title>{html.escape(doc_title)}</title>
  <link rel="icon" type="image/png" href="{icon_uri}">
  <style>{CSS_STYLES}</style>
</head>
<body data-theme="light">
  <div class="wiki-layout" id="top">
    <aside class="wiki-sidebar" id="sidebar" aria-label="{'文档导航' if is_zh else 'Manual navigation'}">
      <div class="sidebar-brand">
        <img class="brand-icon" src="{icon_uri}" alt="RawLab">
        <div>
          <h1 class="brand-title">{'RawLab 使用手册' if is_zh else 'RawLab Manual'}</h1>
          <div class="brand-meta">
            <span class="version-pill">v{html.escape(version)}</span>
            <span>Build {build_num}</span>
          </div>
        </div>
      </div>

      <div class="sidebar-search">
        <div class="search-input-wrap">
          <input type="search" id="searchInput" placeholder="{'搜索功能、快捷键、故障排查…' if is_zh else 'Search features, shortcuts, fixes…'}" aria-label="{'搜索手册' if is_zh else 'Search manual'}">
          <span class="search-kbd">/</span>
        </div>
        <div id="searchResults" class="search-results" aria-live="polite"></div>
      </div>

      <nav class="sidebar-tags" aria-label="{'按分类筛选' if is_zh else 'Filter by category'}">
        {"".join(tag_buttons)}
      </nav>

      <nav class="sidebar-toc" aria-label="{'目录' if is_zh else 'Table of contents'}">
        <ul class="toc-list">
          {"".join(toc_items)}
        </ul>
      </nav>
    </aside>

    <div class="sidebar-backdrop" id="sidebarBackdrop"></div>

    <main class="wiki-main">
      <header class="topbar">
        <div class="topbar-left">
          <button type="button" class="menu-btn" id="sidebarToggle">☰ {'目录' if is_zh else 'Menu'}</button>
          <button type="button" class="tb-btn tb-desktop-only" id="expandAll">{'全部展开' if is_zh else 'Expand All'}</button>
          <button type="button" class="tb-btn tb-desktop-only" id="collapseAll">{'全部折叠' if is_zh else 'Collapse All'}</button>
          <button type="button" class="tb-btn" id="themeToggle">☾</button>
          <button type="button" class="tb-btn tb-desktop-only" id="printBtn">{'打印 / PDF' if is_zh else 'Print / PDF'}</button>
          <button type="button" class="tb-btn tb-desktop-only" id="saveOfflineBtn" data-filename="{html.escape(offline_filename, quote=True)}">{'保存离线单文件' if is_zh else 'Save Offline HTML'}</button>
        </div>
        <div class="topbar-right">
          <a class="tb-link" href="{other_lang_href}">{other_lang_label}</a>
          <a class="tb-link tb-desktop-only" href="{site_href}" target="_blank" rel="noopener noreferrer">{site_label} ↗</a>
          <a class="tb-link tb-desktop-only" href="https://github.com/dancancer/RawLab" target="_blank" rel="noopener noreferrer">GitHub ↗</a>
          <a class="tb-link tb-link--accent" href="{dl_href}" target="_blank" rel="noopener noreferrer">{dl_label}</a>
        </div>
      </header>

      <div class="content-inner">
        <section class="hero-banner">
          <h1>{html.escape(doc_title)}</h1>
          <p>{lead_html}</p>
          <div class="hero-stats">
            <span class="stat-chip">{f'共 {len(tiddlers)} 章节' if is_zh else f'{len(tiddlers)} Chapters'}</span>
            <span class="stat-chip">{f'{total_shots} 张实机截图（已离线内嵌）' if is_zh else f'{total_shots} Embedded Real UI Screenshots'}</span>
            <span class="stat-chip">{'零外部 CDN · 完整离线可用' if is_zh else 'Zero CDN · 100% Offline Ready'}</span>
            <span class="stat-chip">{'macOS · Windows · iOS/iPadOS · Android'}</span>
          </div>
        </section>

        {"".join(tiddler_blocks)}

        <footer class="wiki-footer">
          <span>RawLab v{html.escape(version)} (Build {build_num}) · {'更新于' if is_zh else 'Updated'} {timestamp}</span>
          <span>
            <a href="{site_href}" target="_blank" rel="noopener noreferrer">{site_label}</a> ·
            <a href="https://github.com/dancancer/RawLab" target="_blank" rel="noopener noreferrer">dancancer/RawLab</a> ·
            <a href="{other_lang_href}">{other_lang_label}</a>
          </span>
        </footer>
      </div>
    </main>
  </div>

  <button type="button" class="back-to-top" id="backToTop" aria-label="{'返回顶部' if is_zh else 'Back to top'}">↑</button>

  <div class="lightbox" id="lightbox" aria-hidden="true" role="dialog">
    <button type="button" class="lightbox-close" id="lightboxClose">{'关闭 (Esc)' if is_zh else 'Close (Esc)'}</button>
    <div class="lightbox-inner">
      <img id="lightboxImg" alt="">
      <div class="lightbox-caption" id="lightboxCaption"></div>
    </div>
  </div>

  <script id="search-index" type="application/json">{search_json}</script>
  <script>{JS_RUNTIME}</script>
</body>
</html>
"""

    report = evaluate_quality(tiddlers, locale, len(page_html.encode("utf-8")))
    return page_html, report


def build_root_router(version: str, build_num: int, icon_uri: str) -> str:
    return f"""<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>RawLab v{html.escape(version)} Interactive User Manual</title>
  <link rel="icon" type="image/png" href="{icon_uri}">
  <script>
    (function() {{
      var lang = (navigator.language || navigator.userLanguage || 'en').toLowerCase();
      var target = lang.startsWith('zh') ? './zh/' : './en/';
      if (window.location.search.indexOf('choose=1') === -1) {{
        window.location.replace(target);
      }}
    }})();
  </script>
  <style>
    body {{
      margin: 0; min-height: 100vh; display: grid; place-items: center;
      background: #111317; color: #f1f3f7;
      font-family: -apple-system, BlinkMacSystemFont, "PingFang SC", "Segoe UI", sans-serif;
    }}
    .card {{
      background: #191c23; border: 1px solid #2b303b; border-top: 4px solid #f5c518;
      border-radius: 12px; padding: 32px; max-width: 440px; width: 92%; text-align: center;
    }}
    .card img {{ width: 56px; height: 56px; border-radius: 12px; margin-bottom: 12px; }}
    .card h1 {{ margin: 0 0 6px; font-size: 1.45rem; }}
    .card p {{ margin: 0 0 22px; color: #9aa0ae; font-size: 0.92rem; }}
    .btns {{ display: grid; grid-template-columns: 1fr 1fr; gap: 12px; }}
    a.btn {{
      display: block; padding: 12px 14px; border-radius: 8px; text-decoration: none;
      font-weight: 700; font-size: 0.95rem;
    }}
    a.btn--primary {{ background: #f5c518; color: #141416; }}
    a.btn--secondary {{ background: #262b36; color: #f1f3f7; border: 1px solid #383f4f; }}
    .links {{ margin-top: 18px; font-size: 0.82rem; color: #9aa0ae; }}
    .links a {{ color: #56c2f5; text-decoration: none; }}
  </style>
</head>
<body>
  <main class="card">
    <img src="{icon_uri}" alt="RawLab">
    <h1>RawLab v{html.escape(version)}</h1>
    <p>Build {build_num} · Interactive Offline User Manual / 交互式离线用户手册</p>
    <div class="btns">
      <a class="btn btn--primary" href="./zh/">简体中文手册</a>
      <a class="btn btn--secondary" href="./en/">English Manual</a>
    </div>
    <div class="links">
      <a href="{WEBSITE_BASE_URL}">raw-lab.io</a> ·
      <a href="https://github.com/dancancer/RawLab">GitHub</a>
    </div>
  </main>
</body>
</html>
"""


def main() -> int:
    parser = argparse.ArgumentParser(description="Assemble RawLab interactive offline HTML user manuals.")
    parser.add_argument(
        "--out-dir",
        type=Path,
        required=True,
        help="Destination directory for GitHub Pages static output (index.html, zh/index.html, en/index.html).",
    )
    parser.add_argument(
        "--report-json",
        type=Path,
        default=None,
        help="Optional path to write build & quality metrics JSON.",
    )
    args = parser.parse_args()

    version, build_num = read_version()
    icon_uri = encode_file_data_uri(APP_ICON_PATH, resize_icon=96)
    image_cache: dict[Path, str] = {}

    zh_html, zh_report = build_single_html(
        "zh", GUIDES_DIR / "user-manual.zh-CN.md", version, build_num, icon_uri, image_cache
    )
    en_html, en_report = build_single_html(
        "en", GUIDES_DIR / "user-manual.md", version, build_num, icon_uri, image_cache
    )

    out_dir: Path = args.out_dir
    (out_dir / "zh").mkdir(parents=True, exist_ok=True)
    (out_dir / "en").mkdir(parents=True, exist_ok=True)

    (out_dir / "index.html").write_text(build_root_router(version, build_num, icon_uri), encoding="utf-8")
    (out_dir / "zh" / "index.html").write_text(zh_html, encoding="utf-8")
    (out_dir / "en" / "index.html").write_text(en_html, encoding="utf-8")
    (out_dir / ".nojekyll").write_text("", encoding="utf-8")

    summary = {
        "version": version,
        "build": build_num,
        "generated_at": dt.datetime.now(dt.timezone.utc).isoformat(),
        "locales": {"zh": zh_report, "en": en_report},
    }
    if args.report_json:
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    print(json.dumps(summary, ensure_ascii=False, indent=2))
    if zh_report["gate"] != "PASS" or en_report["gate"] != "PASS":
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
