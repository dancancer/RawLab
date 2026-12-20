//! C1-smooth extended-linear highlight extension (`encoding = 2`).
//!
//! Combines RawLab's calibrated EV 0 display-encoded sRGB output (`D`) with
//! scene-linear highlight headroom (`S`, from `x3f_core::prepare_scene_linear`)
//! above the display white knee so negative Exposure, `BasicToneV3` Highlights,
//! Local Masks, Film LUTs, and HDR recover real Foveon highlight detail while
//! preserving EV 0 appearance.

use crate::dp1s::srgb_decode;
use std::sync::atomic::{AtomicBool, Ordering};

/// sRGB threshold corresponding to linear ~0.90 (`srgb_encode(0.90) ≈ 0.9547`).
const BRIGHT_SRGB_THRESHOLD: f32 = 0.955;
const BRIGHT_PIXEL_MIN_COUNT: usize = 16;
/// Safety ceiling (+4.0 EV above display white) guarding against hot-pixel spikes.
const EXTENDED_LINEAR_CAP: f64 = 16.0;

#[inline]
fn smoothstep(a: f64, b: f64, x: f64) -> f64 {
    let t = ((x - a) / (b - a)).clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

#[inline]
fn quad_pos(u: f64, d: f64) -> f64 {
    if u > 0.0 {
        (u * u) / (u + d)
    } else {
        0.0
    }
}

fn median(values: &mut [f64]) -> Option<f64> {
    if values.is_empty() {
        return None;
    }
    let mid = values.len() / 2;
    let (_, nth, _) = values.select_nth_unstable_by(mid, |a, b| a.total_cmp(b));
    Some(*nth)
}

/// Fast check for whether the display-encoded sRGB buffer has enough bright
/// highlights to benefit from scene-linear extension above `1.0`.
pub fn has_bright_highlights(disp_srgb: &[f32]) -> bool {
    let mut count = 0usize;
    for px in disp_srgb.chunks_exact(3) {
        if px[0].max(px[1]).max(px[2]) > BRIGHT_SRGB_THRESHOLD {
            count += 1;
            if count >= BRIGHT_PIXEL_MIN_COUNT {
                return true;
            }
        }
    }
    false
}

/// Fuse display-encoded sRGB `disp_srgb` (`[0, 1]`) and scene-linear RGB
/// `scene_lin` (scaled by `scene_gain`) into extended-linear sRGB (`[0, 16]`).
pub fn extend_srgb_to_linear(
    disp_srgb: &[f32],
    scene_lin: &[f32],
    scene_gain: [f64; 3],
    cancel: &AtomicBool,
) -> Result<Vec<f32>, String> {
    if disp_srgb.len() != scene_lin.len() || disp_srgb.len() % 3 != 0 {
        return Err("Invalid highlight extension buffer dimensions".into());
    }
    if cancel.load(Ordering::Relaxed) {
        return Err("X3F conversion cancelled".into());
    }
    let num_pixels = disp_srgb.len() / 3;
    let stride = if num_pixels >= 4096 { 16 } else { 1 };
    let cap_est = num_pixels / stride + 1;

    let mut y_ratios = Vec::with_capacity(cap_est / 4);
    let mut c_ratios: [Vec<f64>; 3] = [
        Vec::with_capacity(cap_est / 4),
        Vec::with_capacity(cap_est / 4),
        Vec::with_capacity(cap_est / 4),
    ];
    let mut k_vals: [Vec<f64>; 3] = [Vec::new(), Vec::new(), Vec::new()];

    for idx in (0..num_pixels).step_by(stride) {
        let base = idx * 3;
        let d = [
            srgb_decode((disp_srgb[base] as f64).clamp(0.0, 1.0)),
            srgb_decode((disp_srgb[base + 1] as f64).clamp(0.0, 1.0)),
            srgb_decode((disp_srgb[base + 2] as f64).clamp(0.0, 1.0)),
        ];
        let s = [
            (scene_lin[base] as f64 * scene_gain[0]).max(0.0),
            (scene_lin[base + 1] as f64 * scene_gain[1]).max(0.0),
            (scene_lin[base + 2] as f64 * scene_gain[2]).max(0.0),
        ];
        let yd = 0.2126 * d[0] + 0.7152 * d[1] + 0.0722 * d[2];
        let ys = 0.2126 * s[0] + 0.7152 * s[1] + 0.0722 * s[2];
        let dmax = d[0].max(d[1]).max(d[2]);
        let smin = s[0].min(s[1]).min(s[2]);
        if (0.30..=0.78).contains(&yd) && dmax <= 0.90 && smin > 0.02 && ys > 0.02 {
            y_ratios.push(yd / ys);
        }
        for c in 0..3 {
            if (0.28..=0.80).contains(&d[c]) && s[c] > 0.02 {
                c_ratios[c].push(d[c] / s[c]);
            }
            if (0.92..=0.995).contains(&d[c]) && s[c] > 0.05 {
                k_vals[c].push(s[c]);
            }
        }
    }

    let alpha_y = if y_ratios.len() >= 64 {
        median(&mut y_ratios).unwrap_or(1.0).clamp(0.4, 5.0)
    } else {
        1.0
    };
    let mut alpha = [alpha_y; 3];
    let mut s_knee = [1.05_f64; 3];
    for c in 0..3 {
        if c_ratios[c].len() >= 64 {
            alpha[c] = median(&mut c_ratios[c])
                .unwrap_or(alpha_y)
                .clamp(0.65 * alpha_y, 1.55 * alpha_y);
        }
        if k_vals[c].len() >= 32 {
            s_knee[c] = (median(&mut k_vals[c]).unwrap_or(1.05) * alpha[c]).clamp(0.95, 3.0);
        }
    }

    let mut out = Vec::new();
    out.try_reserve_exact(disp_srgb.len())
        .map_err(|_| "Insufficient memory for extended-linear X3F output")?;

    for (idx, (dp, sp)) in disp_srgb
        .chunks_exact(3)
        .zip(scene_lin.chunks_exact(3))
        .enumerate()
    {
        if idx % 4096 == 0 && cancel.load(Ordering::Relaxed) {
            return Err("X3F conversion cancelled".into());
        }
        for c in 0..3 {
            let d = srgb_decode((dp[c] as f64).clamp(0.0, 1.0));
            let s = (sp[c] as f64 * scene_gain[c]).max(0.0);
            let gate = smoothstep(0.85, 0.97, d);
            let u = (alpha[c] * s - s_knee[c]).max(0.0);
            let ext = (d + gate * quad_pos(u, 0.15)).clamp(0.0, EXTENDED_LINEAR_CAP);
            out.push(ext as f32);
        }
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn srgb_encode(x: f64) -> f64 {
        let x = x.clamp(0.0, 1.0);
        if x <= 0.0031308 {
            x * 12.92
        } else {
            1.055 * x.powf(1.0 / 2.4) - 0.055
        }
    }

    #[test]
    fn has_bright_highlights_skips_unclipped_and_triggers_on_bright_pixels() {
        let dark = vec![0.5_f32; 300];
        assert!(!has_bright_highlights(&dark));

        let mut few = vec![0.5_f32; 300];
        for i in 0..10 {
            few[i * 3] = 0.99;
        }
        assert!(!has_bright_highlights(&few));

        for i in 0..20 {
            few[i * 3] = 0.99;
        }
        assert!(has_bright_highlights(&few));
    }

    #[test]
    fn extend_srgb_to_linear_preserves_midtones_and_recovers_monotone_headroom() {
        // 512-pixel synthetic ramp: scene rises from 0.05 to 3.0 (plus a 100.0 spike),
        // while display linear rolls off and clips at 1.0 with alpha ≈ 1.5.
        let n = 512usize;
        let mut disp = Vec::with_capacity(n * 3);
        let mut scene = Vec::with_capacity(n * 3);
        for i in 0..n {
            let s = if i == n - 1 {
                100.0
            } else {
                0.05 + 2.95 * (i as f64 / (n - 2) as f64)
            };
            let d_lin = (1.5 * s).min(1.0);
            let d_srgb = srgb_encode(d_lin) as f32;
            disp.extend_from_slice(&[d_srgb, d_srgb, d_srgb]);
            scene.extend_from_slice(&[s as f32, s as f32, s as f32]);
        }

        let cancel = AtomicBool::new(false);
        let ext = extend_srgb_to_linear(&disp, &scene, [1.0; 3], &cancel).unwrap();
        assert_eq!(ext.len(), disp.len());

        // Midtones (d_lin <= 0.85) are preserved bit-exact to srgb_decode(disp).
        for i in 0..n {
            let d_lin = srgb_decode(disp[i * 3] as f64);
            if d_lin <= 0.85 {
                assert!(
                    (ext[i * 3] as f64 - d_lin).abs() < 1e-5,
                    "midtone pixel {i} drifted: {} vs {}",
                    ext[i * 3],
                    d_lin
                );
            }
            // EV 0 clamped sRGB matches disp within 1/255.
            let ev0_srgb = srgb_encode((ext[i * 3] as f64).clamp(0.0, 1.0));
            assert!(
                (ev0_srgb - disp[i * 3] as f64).abs() <= 1.0 / 255.0 + 1e-4,
                "EV0 pixel {i} drifted: {ev0_srgb} vs {}",
                disp[i * 3]
            );
        }

        // Highlights recover > 2.0 extended linear headroom monotonically.
        let mut prev = 0.0_f32;
        for i in 0..(n - 1) {
            assert!(
                ext[i * 3] + 1e-5 >= prev,
                "non-monotone at {i}: {} < {prev}",
                ext[i * 3]
            );
            prev = ext[i * 3];
        }
        assert!(
            ext[(n - 2) * 3] > 2.0,
            "expected > 2.0 headroom at ramp top, got {}",
            ext[(n - 2) * 3]
        );
        // Extreme spike is capped cleanly at EXTENDED_LINEAR_CAP (16.0).
        assert!((ext[(n - 1) * 3] - EXTENDED_LINEAR_CAP as f32).abs() < 1e-4);

        // Cancellation is honored.
        cancel.store(true, Ordering::Relaxed);
        assert!(extend_srgb_to_linear(&disp, &scene, [1.0; 3], &cancel).is_err());
    }
}
