use crate::settings::SavedSettings;
use serde::Deserialize;
use std::{
    collections::HashMap,
    sync::{
        atomic::{AtomicBool, Ordering},
        OnceLock,
    },
};

#[derive(Deserialize)]
struct Curve {
    x: Vec<f64>,
    y: Vec<f64>,
}
#[derive(Deserialize)]
struct Tone {
    amount: f64,
    positive: Curve,
    negative: Curve,
}
#[derive(Deserialize)]
struct Fill {
    scale: f64,
    weights: Vec<[f64; 3]>,
}
#[derive(Deserialize)]
struct HighlightShoulder {
    iso50_offset: f64,
    base: f64,
    slope: f64,
    gain_base: f64,
    gain_scale: f64,
    floor: f64,
    gamma: f64,
}
#[derive(Deserialize)]
struct Profile {
    axis: Vec<f64>,
    nodes: Vec<[f64; 3]>,
    color_log_gain_matrix: [[f64; 3]; 3],
    tone_curves: HashMap<String, Tone>,
    highlight_shoulder: HighlightShoulder,
    tone_order: Vec<String>,
    fill: Fill,
}

pub(crate) fn srgb_decode(x: f64) -> f64 {
    if x <= 0.04045 {
        x / 12.92
    } else {
        ((x + 0.055) / 1.055).powf(2.4)
    }
}

fn srgb_encode(x: f64) -> f64 {
    if x <= 0.0031308 {
        x * 12.92
    } else {
        1.055 * x.powf(1.0 / 2.4) - 0.055
    }
}

fn interpolate(x: f64, curve: &Curve) -> f64 {
    let last = curve.x.len() - 1;
    if x <= curve.x[0] {
        return curve.y[0];
    }
    if x >= curve.x[last] {
        return curve.y[last];
    }
    let lo = curve.x.partition_point(|v| *v <= x) - 1;
    let t = (x - curve.x[lo]) / (curve.x[lo + 1] - curve.x[lo]);
    curve.y[lo] + t * (curve.y[lo + 1] - curve.y[lo])
}

fn response(input: &[f32], gain: &[f64; 3], p: &Profile) -> [f64; 3] {
    let n = p.axis.len();
    let mut lo = [0_usize; 3];
    let mut t = [0_f64; 3];
    for c in 0..3 {
        let v = input[c] as f64 * gain[c];
        let x =
            (v.signum() * srgb_encode(v.abs() / (1.0 + v.abs()))).clamp(p.axis[0], p.axis[n - 1]);
        lo[c] = p
            .axis
            .partition_point(|v| *v <= x)
            .saturating_sub(1)
            .min(n - 2);
        t[c] = (x - p.axis[lo[c]]) / (p.axis[lo[c] + 1] - p.axis[lo[c]]);
    }
    let mut out = [0_f64; 3];
    for r in 0..2 {
        for g in 0..2 {
            for b in 0..2 {
                let corner = [r, g, b];
                let mut weight = 1.0;
                for c in 0..3 {
                    weight *= if corner[c] == 1 { t[c] } else { 1.0 - t[c] };
                }
                let node = &p.nodes[((lo[0] + r) * n + lo[1] + g) * n + lo[2] + b];
                for c in 0..3 {
                    out[c] += node[c] * weight;
                }
            }
        }
    }
    out.map(|v| v as f32 as f64)
}

fn box_mean(values: &[f64], width: usize, height: usize, scale: f64) -> Vec<f64> {
    let mut kernel = ((width.max(height) as f64 * scale).round_ties_even() as usize).max(1);
    if kernel % 2 == 0 {
        kernel += 1;
    }
    let radius = kernel / 2;
    let mut horizontal = vec![0.0; values.len()];
    let mut out = vec![0.0; values.len()];
    for y in 0..height {
        let row = &values[y * width..(y + 1) * width];
        let mut sum = (radius + 1) as f64 * row[0];
        for x in 1..=radius {
            sum += row[x.min(width - 1)];
        }
        for x in 0..width {
            horizontal[y * width + x] = sum / kernel as f64;
            sum += row[(x + radius + 1).min(width - 1)] - row[x.saturating_sub(radius)];
        }
    }
    for x in 0..width {
        let mut sum = (radius + 1) as f64 * horizontal[x];
        for y in 1..=radius {
            sum += horizontal[y.min(height - 1) * width + x];
        }
        for y in 0..height {
            out[y * width + x] = sum / kernel as f64;
            sum += horizontal[(y + radius + 1).min(height - 1) * width + x]
                - horizontal[y.saturating_sub(radius) * width + x];
        }
    }
    out
}

fn spp_highlight_scalar(y_pre: f64, amount: f64, shoulder: &HighlightShoulder) -> f64 {
    if y_pre <= 0.0 {
        return 0.0;
    }
    let h_norm = (amount + 2.0) * 0.25;
    let p = shoulder.base.powf((1.0 + shoulder.slope * h_norm).powi(4));
    let a = shoulder.gain_base + shoulder.gain_scale * h_norm;
    let g = a * y_pre.max(shoulder.floor).powf(shoulder.gamma);
    let m = y_pre.max(g);
    (y_pre * g / m) / ((y_pre / m).powf(p) + (g / m).powf(p)).powf(1.0 / p)
}

fn build_highlight_shoulder_curve(amount: f64, shoulder: &HighlightShoulder) -> Curve {
    const LEVELS: usize = 1025;
    let mut xs = Vec::with_capacity(LEVELS);
    let mut ys = Vec::with_capacity(LEVELS);
    let mut lo_prev = 0.0_f64;
    for i in 0..LEVELS {
        let x = i as f64 / (LEVELS - 1) as f64;
        xs.push(x);
        if x <= 0.0 {
            ys.push(0.0);
            continue;
        }
        let ylin = srgb_decode(x);
        let mut lo = lo_prev;
        let mut hi = 4.0_f64;
        for _ in 0..56 {
            let mid = 0.5 * (lo + hi);
            if spp_highlight_scalar(mid, 0.0, shoulder) < ylin {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        let y_pre = 0.5 * (lo + hi);
        lo_prev = lo;
        let yout_lin = spp_highlight_scalar(y_pre, amount, shoulder).clamp(0.0, 1.0);
        ys.push(srgb_encode(yout_lin));
    }
    Curve { x: xs, y: ys }
}

fn fmt_setting_value(v: f64) -> String {
    if v.is_finite() {
        format!("{}", v as f32)
    } else {
        format!("{v}")
    }
}

fn profile() -> Result<&'static Profile, String> {
    static PROFILE: OnceLock<Result<Profile, String>> = OnceLock::new();
    PROFILE
        .get_or_init(|| {
            serde_json::from_str(include_str!("../profiles/dp1s-v1.json"))
                .map_err(|e| format!("Invalid bundled DP1S profile: {e}"))
        })
        .as_ref()
        .map_err(Clone::clone)
}

pub fn scene_gain(s: &SavedSettings) -> Result<[f64; 3], String> {
    if !s.exposure.is_finite()
        || s.color_adjustment
            .iter()
            .any(|v| !v.is_finite() || *v <= 0.0)
    {
        return Err("Invalid saved X3F exposure gain".into());
    }
    let p = profile()?;
    let exposure = s.exposure.clamp(-8.0, 8.0);
    let mut gain = [0_f64; 3];
    for c in 0..3 {
        let color: f64 = (0..3)
            .map(|k| p.color_log_gain_matrix[c][k] * s.color_adjustment[k].log2())
            .sum();
        gain[c] = (color + exposure).exp2();
        if !gain[c].is_finite() {
            return Err("Invalid saved X3F exposure gain".into());
        }
    }
    Ok(gain)
}

pub fn render(
    scene: &[f32],
    width: usize,
    height: usize,
    s: &SavedSettings,
    capture_iso: Option<f64>,
    cancel: &AtomicBool,
) -> Result<Vec<f32>, String> {
    let check = || {
        if cancel.load(Ordering::Relaxed) {
            Err("X3F conversion cancelled".to_string())
        } else {
            Ok(())
        }
    };
    check()?;
    if width == 0
        || height == 0
        || width.checked_mul(height).and_then(|v| v.checked_mul(3)) != Some(scene.len())
        || scene.iter().any(|v| !v.is_finite())
    {
        return Err("Invalid DP1S scene pixels".into());
    }
    let mut invalid = Vec::new();
    for (name, v) in [
        ("exposure", s.exposure),
        ("contrast", s.contrast),
        ("shadow", s.shadow),
        ("highlight", s.highlight),
        ("saturation", s.saturation),
        ("fill_light", s.fill_light),
    ] {
        if !v.is_finite() {
            invalid.push(format!("{name}={}", fmt_setting_value(v)));
        }
    }
    if s.color_adjustment
        .iter()
        .any(|v| !v.is_finite() || *v <= 0.0)
    {
        invalid.push(format!(
            "color_adjustment=[{}, {}, {}]",
            fmt_setting_value(s.color_adjustment[0]),
            fmt_setting_value(s.color_adjustment[1]),
            fmt_setting_value(s.color_adjustment[2])
        ));
    }
    if !invalid.is_empty() {
        return Err(format!(
            "Invalid Classic X3F saved settings ({})",
            invalid.join(", ")
        ));
    }
    // Clamp finite saved adjustments to the monotone/calibrated domain instead of
    // rejecting valid Classic X3F files; saved sharpness and unknown extension slots
    // are ignored because RawLab provides its own sharpening and tone pipeline.
    let contrast = s.contrast.clamp(-0.5, 0.5);
    let shadow = s.shadow.clamp(-0.5, 0.5);
    let highlight = s.highlight.clamp(-2.0, 2.0);
    let saturation = s.saturation.clamp(-2.0, 2.0);
    let fill_light = s.fill_light.clamp(-0.5, 0.6);
    let p = profile()?;
    let gain = scene_gain(s)?;
    let mut image = Vec::new();
    image
        .try_reserve_exact(width * height)
        .map_err(|_| "Insufficient memory for DP1S response")?;
    for row in scene.chunks_exact(width * 3) {
        check()?;
        image.extend(row.chunks_exact(3).map(|v| response(v, &gain, p)));
    }
    let iso_offset = match capture_iso {
        Some(iso) if iso.is_finite() && iso > 0.0 && iso <= 50.0 => {
            p.highlight_shoulder.iso50_offset
        }
        _ => 0.0,
    };
    for name in &p.tone_order {
        check()?;
        if name == "highlight" {
            let eff = highlight + iso_offset;
            if eff == 0.0 {
                continue;
            }
            let hi_curve = build_highlight_shoulder_curve(eff, &p.highlight_shoulder);
            for (i, rgb) in image.iter_mut().enumerate() {
                if i % width == 0 {
                    check()?;
                }
                for v in rgb {
                    *v = interpolate(*v, &hi_curve);
                }
            }
            continue;
        }
        let amount = match name.as_str() {
            "contrast" => contrast,
            "shadow" => shadow,
            _ => return Err("Invalid bundled DP1S control order".into()),
        };
        if amount == 0.0 {
            continue;
        }
        let curve = p
            .tone_curves
            .get(name)
            .ok_or("Missing bundled DP1S tone curve")?;
        let f = amount / curve.amount;
        for (i, rgb) in image.iter_mut().enumerate() {
            if i % width == 0 {
                check()?;
            }
            for v in rgb {
                let positive = interpolate(*v, &curve.positive) - *v;
                let negative = interpolate(*v, &curve.negative) - *v;
                *v += 0.5 * f * (positive - negative) + 0.5 * f * f * (positive + negative);
            }
        }
    }
    if saturation != 0.0 {
        for (i, rgb) in image.iter_mut().enumerate() {
            if i % width == 0 {
                check()?;
            }
            let linear = rgb.map(srgb_decode);
            let luma = linear[0] * 0.2126 + linear[1] * 0.7152 + linear[2] * 0.0722;
            for c in 0..3 {
                rgb[c] = srgb_encode(luma + (1.0 + 0.5 * saturation) * (linear[c] - luma));
            }
        }
    }
    for rgb in &mut image {
        for v in rgb {
            *v = v.clamp(0.0, 1.0);
        }
    }
    if fill_light != 0.0 {
        check()?;
        let luma: Vec<f64> = image
            .iter()
            .map(|rgb| {
                srgb_decode(rgb[0]) * 0.2126
                    + srgb_decode(rgb[1]) * 0.7152
                    + srgb_decode(rgb[2]) * 0.0722
            })
            .collect();
        let local = box_mean(&luma, width, height, p.fill.scale);
        let amount = fill_light;
        for (i, rgb) in image.iter_mut().enumerate() {
            if i % width == 0 {
                check()?;
            }
            let light = luma[i];
            let pixel = [
                1.0,
                rgb[0],
                rgb[1],
                rgb[2],
                light,
                light * light,
                rgb[0] * (1.0 - rgb[0]),
                rgb[1] * (1.0 - rgb[1]),
                rgb[2] * (1.0 - rgb[2]),
            ];
            let mut features = [0.0; 20];
            for k in 0..9 {
                features[k] = amount * pixel[k];
                features[9 + k] = amount * amount * pixel[k];
            }
            features[18] = amount * (local[i] - light);
            features[19] = amount * amount * (local[i] - light);
            for c in 0..3 {
                rgb[c] += (0..20)
                    .map(|k| features[k] * p.fill.weights[k][c])
                    .sum::<f64>();
            }
        }
    }
    check()?;
    let mut out = Vec::new();
    out.try_reserve_exact(scene.len())
        .map_err(|_| "Insufficient memory for DP1S output")?;
    out.extend(image.into_iter().flat_map(|rgb| rgb.map(|v| v as f32)));
    if out.iter().any(|v| !v.is_finite()) {
        return Err("Nonfinite DP1S response".into());
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde::Deserialize;

    #[derive(Deserialize)]
    struct Case {
        #[serde(default)]
        capture_iso: Option<f64>,
        settings: SavedSettings,
        expected: Vec<f32>,
    }
    #[derive(Deserialize)]
    struct Fixture {
        width: usize,
        height: usize,
        scene: Vec<f32>,
        cases: Vec<Case>,
    }

    #[test]
    fn calibrated_response_matches_independent_python_fixture() {
        let fixture: Fixture =
            serde_json::from_str(include_str!("../tests/fixtures/dp1s-response.json")).unwrap();
        for case in fixture.cases {
            let actual = render(
                &fixture.scene,
                fixture.width,
                fixture.height,
                &case.settings,
                case.capture_iso,
                &AtomicBool::new(false),
            )
            .unwrap();
            let max = actual
                .iter()
                .zip(&case.expected)
                .map(|(a, b)| (a - b).abs())
                .fold(0_f32, f32::max);
            assert!(max < 0.000002, "response differs by {max}");
        }
    }

    #[test]
    fn highlight_shoulder_curve_is_monotone_across_iso100_and_iso50_extents() {
        let p: Profile =
            serde_json::from_str(include_str!("../profiles/dp1s-v1.json")).unwrap();
        for amount in [
            -2.0, -1.5, -1.2, -1.0, -0.6, -0.5, -0.25, 0.25, 0.3, 0.5, 0.8, 1.3, 2.0, 2.8,
        ] {
            let curve = build_highlight_shoulder_curve(amount, &p.highlight_shoulder);
            assert_eq!(curve.x.len(), 1025);
            assert_eq!(curve.y.len(), 1025);
            assert_eq!(curve.y[0], 0.0);
            assert!(curve.y[1024] <= 1.0);
            for w in curve.y.windows(2) {
                assert!(
                    w[1] >= w[0],
                    "non-monotone highlight shoulder at amount {amount}: {} > {}",
                    w[0],
                    w[1]
                );
            }
        }
    }

    #[test]
    fn saved_highlight_full_spp_range_renders_and_rejections_name_offending_fields() {
        let scene = vec![0.8_f32; 2 * 2 * 3];
        let base_settings = || SavedSettings {
            width: 2,
            height: 2,
            white_balance: "Sunlight".into(),
            color_adjustment: [1.0; 3],
            ..Default::default()
        };
        let neutral = render(
            &scene,
            2,
            2,
            &base_settings(),
            Some(200.0),
            &AtomicBool::new(false),
        )
        .unwrap();
        for (highlight, iso) in [
            (-2.0, Some(200.0)),
            (-2.0, Some(50.0)),
            (-0.6, Some(200.0)),
            (2.0, Some(200.0)),
            (2.0, Some(50.0)),
        ] {
            let mut s = base_settings();
            s.highlight = highlight;
            let out = render(&scene, 2, 2, &s, iso, &AtomicBool::new(false))
                .unwrap_or_else(|e| panic!("highlight={highlight} iso={iso:?} failed: {e}"));
            assert_eq!(out.len(), scene.len());
            assert!(out.iter().all(|v| v.is_finite() && (0.0..=1.0).contains(v)));
            if iso == Some(200.0) && highlight < 0.0 {
                assert!(
                    out.iter().zip(&neutral).all(|(a, b)| a < b),
                    "negative highlight {highlight} should pull bright tones below neutral"
                );
            } else if iso == Some(200.0) && highlight > 0.0 {
                assert!(
                    out.iter().zip(&neutral).all(|(a, b)| a >= b),
                    "positive highlight {highlight} should keep bright tones at/above neutral"
                );
            }
        }

        // Saved sharpness, Monochrome WB, unknown extension slots, and out-of-range
        // finite sliders must render cleanly (clamped to safe bounds) instead of failing.
        for settings in [
            SavedSettings {
                sharpness: -0.4,
                ..base_settings()
            },
            SavedSettings {
                sharpness: 0.4,
                shadow: -0.6,
                ..base_settings()
            },
            SavedSettings {
                white_balance: "Monochrome".into(),
                unknown: vec![(13, 0.5)],
                ..base_settings()
            },
            SavedSettings {
                saturation: 1.5,
                ..base_settings()
            },
        ] {
            let out = render(&scene, 2, 2, &settings, Some(200.0), &AtomicBool::new(false))
                .expect("valid Classic saved settings should render");
            assert!(out.iter().all(|v| v.is_finite() && (0.0..=1.0).contains(v)));
        }
        assert_eq!(
            render(
                &scene,
                2,
                2,
                &SavedSettings {
                    contrast: 0.8,
                    ..base_settings()
                },
                Some(200.0),
                &AtomicBool::new(false)
            )
            .unwrap(),
            render(
                &scene,
                2,
                2,
                &SavedSettings {
                    contrast: 0.5,
                    ..base_settings()
                },
                Some(200.0),
                &AtomicBool::new(false)
            )
            .unwrap()
        );
        assert_eq!(
            render(
                &scene,
                2,
                2,
                &SavedSettings {
                    highlight: -2.5,
                    ..base_settings()
                },
                Some(200.0),
                &AtomicBool::new(false)
            )
            .unwrap(),
            render(
                &scene,
                2,
                2,
                &SavedSettings {
                    highlight: -2.0,
                    ..base_settings()
                },
                Some(200.0),
                &AtomicBool::new(false)
            )
            .unwrap()
        );
        assert_eq!(
            render(
                &scene,
                2,
                2,
                &SavedSettings {
                    fill_light: 1.0,
                    ..base_settings()
                },
                Some(200.0),
                &AtomicBool::new(false)
            )
            .unwrap(),
            render(
                &scene,
                2,
                2,
                &SavedSettings {
                    fill_light: 0.6,
                    ..base_settings()
                },
                Some(200.0),
                &AtomicBool::new(false)
            )
            .unwrap()
        );

        let corrupt_cases: Vec<(SavedSettings, &str)> = vec![
            (
                SavedSettings {
                    highlight: f64::NAN,
                    ..base_settings()
                },
                "highlight=NaN",
            ),
            (
                SavedSettings {
                    color_adjustment: [0.0, 1.0, 1.0],
                    ..base_settings()
                },
                "color_adjustment=[0, 1, 1]",
            ),
        ];
        for (settings, expected_detail) in corrupt_cases {
            let err = render(&scene, 2, 2, &settings, Some(200.0), &AtomicBool::new(false))
                .expect_err("corrupt non-finite/non-positive settings must be rejected");
            assert!(
                err.contains(expected_detail),
                "expected '{expected_detail}' in error: {err}"
            );
        }
    }
}
