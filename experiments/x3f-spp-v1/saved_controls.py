"""由单参数 SPP 对照校准的实验响应；不声称是官方处理公式。"""

import numpy as np
from calibration import srgb_decode, srgb_encode


def fit_curve(source, target, levels=1025):
    source = np.asarray(source, dtype=np.float64).ravel()
    target = np.asarray(target, dtype=np.float64).ravel()
    if source.shape != target.shape or not np.all(np.isfinite(source)) or not np.all(np.isfinite(target)):
        raise ValueError("Invalid curve samples")
    indices = np.clip(np.rint(source * (levels - 1)).astype(int), 0, levels - 1)
    count = np.bincount(indices, minlength=levels)
    sums = np.bincount(indices, weights=target, minlength=levels)
    xsum = np.bincount(indices, weights=source, minlength=levels)
    valid = np.flatnonzero(count)
    if len(valid) < 2:
        raise ValueError("Not enough curve input variation")
    blocks = []
    for index in valid:
        blocks.append([index, index, count[index], sums[index]])
        while len(blocks) > 1 and blocks[-2][3] / blocks[-2][2] > blocks[-1][3] / blocks[-1][2]:
            right = blocks.pop(); left = blocks.pop()
            blocks.append([left[0], right[1], left[2] + right[2], left[3] + right[3]])
    values = np.zeros(levels)
    for first, last, weight, total in blocks:
        values[first:last + 1] = total / weight
    positions = np.linspace(0, 1, levels)
    fitted = np.interp(positions, xsum[valid] / count[valid], values[valid])
    return {"x": positions.tolist(), "y": np.clip(fitted, 0, 1).tolist()}


def curve_lookup(curve, values):
    return np.interp(values, curve["x"], curve["y"])


def _spp_highlight_scalar(y_pre: float, amount: float, shoulder: dict) -> float:
    if y_pre <= 0.0:
        return 0.0
    h_norm = (amount + 2.0) * 0.25
    p = shoulder["base"] ** ((1.0 + shoulder["slope"] * h_norm) ** 4)
    a = shoulder["gain_base"] + shoulder["gain_scale"] * h_norm
    g = a * (max(y_pre, shoulder["floor"]) ** shoulder["gamma"])
    m = max(y_pre, g)
    return (y_pre * g / m) / (((y_pre / m) ** p + (g / m) ** p) ** (1.0 / p))


def build_highlight_shoulder_curve(amount: float, shoulder: dict, levels: int = 1025) -> dict:
    if not (-0.500001 <= amount <= 1.300001):
        raise ValueError("Effective highlight amount is outside the calibrated Classic range")
    xs = [i / (levels - 1) for i in range(levels)]
    ys = []
    lo_prev = 0.0
    for x in xs:
        if x <= 0.0:
            ys.append(0.0)
            continue
        ylin = x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4
        lo, hi = lo_prev, 4.0
        for _ in range(56):
            mid = 0.5 * (lo + hi)
            if _spp_highlight_scalar(mid, 0.0, shoulder) < ylin:
                lo = mid
            else:
                hi = mid
        y_pre = 0.5 * (lo + hi)
        lo_prev = lo
        yout_lin = min(max(_spp_highlight_scalar(y_pre, amount, shoulder), 0.0), 1.0)
        yout = yout_lin * 12.92 if yout_lin <= 0.0031308 else 1.055 * (yout_lin ** (1.0 / 2.4)) - 0.055
        ys.append(yout)
    return {"x": xs, "y": ys}


def apply_highlight_shoulder(image, amount: float, shoulder: dict):
    if amount == 0.0:
        return np.asarray(image).copy()
    curve = build_highlight_shoulder_curve(amount, shoulder)
    return curve_lookup(curve, image)


def apply_curve(image, amount, curves):
    if amount == 0:
        return np.asarray(image).copy()
    unit = curves["amount"]
    if abs(amount) > unit + 1e-6:
        raise ValueError("Saved tone control is outside the calibrated range")
    positive = curve_lookup(curves["positive"], image) - image
    negative = curve_lookup(curves["negative"], image) - image
    factor = amount / unit
    return image + .5 * factor * (positive - negative) + .5 * factor ** 2 * (positive + negative)


def apply_saturation(image, amount):
    if amount == 0:
        return np.asarray(image).copy()
    if not -.5 <= amount <= .5:
        raise ValueError("Saved saturation is outside the calibrated range")
    linear = srgb_decode(image)
    luma = (linear @ [.2126, .7152, .0722])[..., None]
    return srgb_encode(luma + (1 + .5 * amount) * (linear - luma))


def box_mean(image, scale):
    kernel = max(1, int(round(max(image.shape) * scale)))
    if kernel % 2 == 0:
        kernel += 1
    radius = kernel // 2
    padded = np.pad(image, ((radius, radius), (radius, radius)), mode="edge")
    integral = np.pad(padded, ((1, 0), (1, 0))).cumsum(0).cumsum(1)
    return (integral[kernel:, kernel:] - integral[:-kernel, kernel:]
            - integral[kernel:, :-kernel] + integral[:-kernel, :-kernel]) / kernel ** 2


def apply_fill(image, amount, model, chunk_rows=128):
    if amount == 0:
        return np.asarray(image).copy()
    if not -.5 <= amount <= .600001:
        raise ValueError("Saved Fill Light is outside the experimental range")
    if chunk_rows < 1:
        raise ValueError("Chunk rows must be positive")
    luma = srgb_decode(image) @ [.2126, .7152, .0722]
    local = box_mean(luma, model["scale"]) - luma
    weights = np.asarray(model["weights"])
    output = np.empty(image.shape, dtype=np.float32)
    for y in range(0, image.shape[0], chunk_rows):
        block = image[y:y + chunk_rows]
        rgb = block.reshape(-1, 3)
        light = luma[y:y + chunk_rows].ravel()
        pixel = np.column_stack([np.ones(len(rgb)), rgb, light, light ** 2, rgb * (1 - rgb)])
        contrast = local[y:y + chunk_rows].ravel()
        features = np.column_stack([amount * pixel, amount ** 2 * pixel,
                                    amount * contrast, amount ** 2 * contrast])
        output[y:y + chunk_rows] = (rgb + features @ weights).reshape(block.shape)
    return output
