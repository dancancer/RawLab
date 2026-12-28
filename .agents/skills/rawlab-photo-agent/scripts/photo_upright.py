"""Tilt of a photo from many edges at once (needs numpy).

The agent boxes the buildings or the far edge of open water. This module finds every long straight edge inside the
boxes and reads the common tilt, so one leaning pole or one badly placed line cannot decide.
"""
from __future__ import annotations

import math

import numpy as np
from PIL import Image

MAX_LEAN = 8.0      # degrees; steeper edges are not uprights
AGREE = 0.5         # degrees; an edge this close to the common rule supports it


def upright_edges(im: Image.Image, boxes: list[tuple[float, float, float, float]], contrast: float = 40) -> np.ndarray:
    """Rows of (x from the middle in picture widths, slope in degrees, length in pixels), one per straight edge."""
    a = np.asarray(im.convert("L"), dtype=np.float32)
    h, w = a.shape
    a = (a + np.roll(a, 1, 0) + np.roll(a, -1, 0)) / 3
    across, down = np.zeros_like(a), np.zeros_like(a)
    across[:, 2:-2] = a[:, 3:-1] + a[:, 4:] - a[:, :-4] - a[:, 1:-3]
    down[2:-2] = a[3:-1] + a[4:] - a[:-4] - a[1:-3]
    m = np.abs(across)
    inside = np.zeros(m.shape, dtype=bool)
    for x0, y0, x1, y1 in boxes:
        inside[int(y0 * h):int(y1 * h), int(x0 * w):int(x1 * w)] = True
    left, right = np.roll(m, 1, 1), np.roll(m, -1, 1)
    peak = inside & (m > contrast) & (m > 2.2 * np.abs(down)) & (m >= left) & (m > right)
    peak[:, :4] = peak[:, -4:] = False
    peak[:3] = peak[-3:] = False
    between = np.clip((left - right) / (2 * (left - 2 * m + right) - 1e-6), -0.5, 0.5)   # position between two pixels
    used, found, need = np.zeros_like(peak), [], max(40, 0.05 * h)
    for y, x in zip(*np.nonzero(peak)):
        if used[y, x]:
            continue
        sign, points, row, col, missed, drift = np.sign(across[y, x]), [], y, x, 0, 0.0
        while row < h - 3 and missed <= 3:   # follow the edge downward, small gaps allowed
            near = int(round(col + drift))
            hit = next((k for k in (near, near - 1, near + 1) if 0 < k < w - 1 and peak[row, k] and np.sign(across[row, k]) == sign), None)
            if hit is None:
                missed += 1
            else:
                missed, col = 0, hit
                used[row, hit] = True
                points.append((row, hit + between[row, hit]))
                if len(points) > 12:
                    drift = np.clip((points[-1][1] - points[-12][1]) / (points[-1][0] - points[-12][0]), -0.2, 0.2)
            row += 1
        if len(points) < need * 0.8 or points[-1][0] - points[0][0] < need:
            continue
        p = np.array(points)
        k, b = np.polyfit(p[:, 0], p[:, 1], 1)
        straight = np.abs(p[:, 1] - k * p[:, 0] - b) < 1.2
        if straight.mean() < 0.85:
            continue
        k, b = np.polyfit(p[straight, 0], p[straight, 1], 1)
        slope = math.degrees(math.atan(k))
        if abs(slope) <= MAX_LEAN:
            found.append(((k * p[:, 0].mean() + b) / w - 0.5, slope, p[-1, 0] - p[0, 0]))
    return np.array(found, dtype=float).reshape(-1, 3)


def building_tilt(im: Image.Image, boxes: list) -> dict:
    """Perspective makes uprights lean more the farther out they stand: fit slope = tilt + lean * x, read it at x = 0."""
    edges = upright_edges(im, boxes)
    if len(edges) < 5:
        return {"straighten": 0.0, "trust": False, "edges": len(edges)}
    x, slope, length = edges[:, 0], edges[:, 1], np.minimum(edges[:, 2], 400)
    rng, best, tilt, lean = np.random.default_rng(1), 0.0, 0.0, 0.0
    for _ in range(1500):   # try the rule through two edges, keep the one most edge length agrees with
        i, j = rng.choice(len(edges), 2, replace=False, p=length / length.sum())
        if abs(x[i] - x[j]) < 0.12:
            continue
        k = (slope[j] - slope[i]) / (x[j] - x[i])
        c = slope[i] - k * x[i]
        score = (length * np.clip(1 - np.abs(slope - k * x - c) / AGREE, 0, 1)).sum()
        if abs(k) <= 14 and abs(c) <= 6 and score > best:
            best, tilt, lean = score, c, k
    if not best:
        return {"straighten": 0.0, "trust": False, "edges": len(edges)}
    for _ in range(5):
        fits = np.abs(slope - lean * x - tilt) < AGREE
        lean, tilt = np.polyfit(x[fits], slope[fits], 1, w=np.sqrt(length[fits]))
    fits = np.abs(slope - lean * x - tilt) < AGREE
    weight = length[fits] / length[fits].sum()
    spread = math.sqrt((weight * (x[fits] - (weight * x[fits]).sum()) ** 2).sum())   # edges on one side only cannot tell tilt from perspective
    count, share = int(fits.sum()), float(length[fits].sum() / length.sum())
    return {"straighten": round(float(tilt), 2), "trust": bool(count >= 20 and share >= 0.6 and spread >= 0.18 and abs(tilt) <= 4),
            "edges": count, "agree": round(share, 2), "spread": round(spread, 2)}


def far_edge_tilt(im: Image.Image, box: tuple[float, float, float, float]) -> dict:
    """A far shore or horizon has one slope all along: find the slope most edge length agrees with."""
    x0, y0, x1, y1 = box
    margin = max(0.03, 0.6 * (y1 - y0))
    y0, y1 = max(0.0, y0 - margin), min(1.0, y1 + margin)
    edges = upright_edges(im.transpose(Image.TRANSPOSE), [(y0, x0, y1, x1)], 14)
    if not len(edges):
        return {"straighten": 0.0, "trust": False, "edges": 0}
    slope, length = -edges[:, 1], edges[:, 2]
    tilt = max(np.arange(-6, 6, 0.05), key=lambda v: (length * np.clip(1 - np.abs(slope - v) / 0.35, 0, 1)).sum())
    for _ in range(4):
        fits = np.abs(slope - tilt) < 0.35
        tilt = (length[fits] * slope[fits]).sum() / length[fits].sum()
    share, cover = float(length[fits].sum() / length.sum()), float(length[fits].sum() / im.width)
    return {"straighten": round(float(tilt), 2), "trust": bool(share >= 0.8 and cover >= 0.25 and abs(tilt) <= 4),
            "edges": int(fits.sum()), "agree": round(share, 2), "cover": round(cover, 2)}
