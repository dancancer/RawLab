//! Pre-matrix sensor highlight neutralization and dark-subtracted scaling
//! for Classic TRUE Foveon sensors (such as DP1S) where the camera firmware
//! subtracts `DarkLevel` before TRUE encoding while CAMF `RawSaturationLevel`
//! remains in pre-subtraction ADC counts.

use crate::sysabi::c_char;
use crate::{
    x3f_area16_t, x3f_get_camf_float, x3f_get_camf_signed_vector, x3f_get_camf_unsigned,
    x3f_get_max_raw, x3f_get_prop_entry, x3f_image_area_qtop, x3f_t, Control,
};
use rayon::prelude::*;

/// Per-image CAMF & DarkShield calibration for Classic TRUE pre-dark-subtracted RAWs.
#[derive(Clone, Copy, Debug)]
pub(crate) struct ClassicPredarkCalib {
    pub max_raw: [u32; 3],
    pub dark_level: [i32; 3],
    pub black_level: [f64; 3],
    pub capture_iso: f64,
    pub sensor_iso: f64,
}

impl ClassicPredarkCalib {
    /// Per-layer dark-subtracted physical saturation span in ADC counts.
    #[inline]
    pub fn ci_sat_counts(&self) -> [f64; 3] {
        std::array::from_fn(|c| (self.max_raw[c] as f64) - (self.dark_level[c] as f64))
    }

    /// Uniform ADC count unit preserving inter-layer raw count ratios for CAMF matrices.
    #[inline]
    pub fn unit_counts(&self) -> f64 {
        let sat = self.ci_sat_counts();
        ((sat[0] + sat[1] + sat[2]) / 3.0).max(1.0)
    }

    /// ISO-dependent onset ratio `fix / apr` matching Classic F13 7-arg neutralization.
    #[inline]
    pub fn fix_ratio(&self) -> f64 {
        let iso_gain = if self.sensor_iso.is_finite()
            && self.sensor_iso > 1.0
            && self.capture_iso.is_finite()
            && self.capture_iso > 1.0
        {
            self.capture_iso / self.sensor_iso
        } else {
            1.0
        };
        let iso_gain1 = iso_gain.min(2.0);
        let iso_gain2 = iso_gain / iso_gain1.max(1e-6);
        let k1 = if iso_gain1 < 1.0 { 1.6 } else { 1.8 };
        let k2 = if iso_gain2 > 2.0 {
            0.5
        } else if iso_gain2 > 1.0 {
            1.0 - 0.5 * (iso_gain2 - 1.0)
        } else {
            1.0
        };
        (0.5 * k1 * k2).clamp(0.1, 0.98)
    }
}

#[inline]
fn is_valid_predark_levels(
    max_raw: [u32; 3],
    dark_level: [i32; 3],
    black_level: [f64; 3],
) -> bool {
    (0..3).all(|c| {
        let dl = i64::from(dark_level[c]);
        let mr = i64::from(max_raw[c]);
        dl > 100
            && mr > dl + 100
            && mr <= i64::from(u16::MAX)
            && black_level[c].is_finite()
            && black_level[c] < 0.25 * (dl as f64)
    })
}

unsafe fn read_loaded_capture_iso(x3f: *mut x3f_t) -> Option<f64> {
    let mut capture = 0.0f64;
    if unsafe {
        x3f_get_camf_float(
            x3f,
            c"CaptureISO".as_ptr() as *mut c_char,
            &mut capture,
        )
    } != 0
        && capture.is_finite()
        && capture > 0.0
    {
        return Some(capture);
    }
    let mut value: *mut c_char = std::ptr::null_mut();
    if unsafe { x3f_get_prop_entry(x3f, c"ISO".as_ptr() as *mut c_char, &mut value) } != 0
        && !value.is_null()
    {
        if let Ok(text) = unsafe { std::ffi::CStr::from_ptr(value) }.to_str() {
            if let Ok(parsed) = text.trim().parse::<f64>() {
                if parsed.is_finite() && parsed > 0.0 {
                    return Some(parsed);
                }
            }
        }
    }
    None
}

/// Detect Classic TRUE RAWs whose decoded stream already has `DarkLevel` subtracted
/// (`DarkShield` `black_level << DarkLevel`) while `x3f_get_max_raw` reports unsubtracted
/// `RawSaturationLevel`. Merrill and Quattro declare `ImageDepth` and return `None`.
pub(crate) unsafe fn probe_classic_predark(
    x3f: *mut x3f_t,
    original_image: *mut x3f_area16_t,
) -> Option<ClassicPredarkCalib> {
    if x3f.is_null() || original_image.is_null() {
        return None;
    }
    let raw_area = unsafe { &mut *original_image };
    if raw_area.data.is_null() || raw_area.channels < 3 || raw_area.rows == 0 || raw_area.columns == 0
    {
        return None;
    }
    let mut image_depth: u32 = 0;
    if unsafe {
        x3f_get_camf_unsigned(
            x3f,
            c"ImageDepth".as_ptr() as *mut c_char,
            &mut image_depth,
        )
    } != 0
    {
        return None;
    }
    let mut qtop: x3f_area16_t = unsafe { std::mem::zeroed() };
    if unsafe { x3f_image_area_qtop(x3f, &mut qtop) } != 0 {
        return None;
    }
    if !unsafe { crate::meta::is_true_engine(x3f) } {
        return None;
    }
    let mut max_raw = [0u32; 3];
    if unsafe { x3f_get_max_raw(x3f, max_raw.as_mut_ptr()) } == 0 {
        return None;
    }
    let mut dark_level = [0i32; 3];
    if unsafe {
        x3f_get_camf_signed_vector(
            x3f,
            c"DarkLevel".as_ptr() as *mut c_char,
            dark_level.as_mut_ptr(),
        )
    } == 0
    {
        return None;
    }
    let mut black_level = [0.0f64; 3];
    let mut black_dev = [0.0f64; 3];
    if unsafe {
        crate::process::get_black_level(
            x3f,
            raw_area,
            1,
            3,
            black_level.as_mut_ptr(),
            black_dev.as_mut_ptr(),
        )
    } == 0
    {
        return None;
    }
    if !is_valid_predark_levels(max_raw, dark_level, black_level) {
        return None;
    }
    let capture_iso = unsafe { read_loaded_capture_iso(x3f) }.unwrap_or(100.0);
    let mut raw_sensor_iso = 0.0f64;
    let sensor_iso = if unsafe {
        x3f_get_camf_float(
            x3f,
            c"SensorISO".as_ptr() as *mut c_char,
            &mut raw_sensor_iso,
        )
    } != 0
        && raw_sensor_iso.is_finite()
        && raw_sensor_iso > 0.0
    {
        raw_sensor_iso
    } else {
        100.0
    };
    Some(ClassicPredarkCalib {
        max_raw,
        dark_level,
        black_level,
        capture_iso,
        sensor_iso,
    })
}

fn mat3_inv(m: &[f64; 9]) -> Option<[f64; 9]> {
    let det = m[0] * (m[4] * m[8] - m[5] * m[7])
        - m[1] * (m[3] * m[8] - m[5] * m[6])
        + m[2] * (m[3] * m[7] - m[4] * m[6]);
    if !det.is_finite() || det.abs() <= 1e-12 {
        return None;
    }
    let inv_det = 1.0 / det;
    Some([
        (m[4] * m[8] - m[5] * m[7]) * inv_det,
        (m[2] * m[7] - m[1] * m[8]) * inv_det,
        (m[1] * m[5] - m[2] * m[4]) * inv_det,
        (m[5] * m[6] - m[3] * m[8]) * inv_det,
        (m[0] * m[8] - m[2] * m[6]) * inv_det,
        (m[2] * m[3] - m[0] * m[5]) * inv_det,
        (m[3] * m[7] - m[4] * m[6]) * inv_det,
        (m[1] * m[6] - m[0] * m[7]) * inv_det,
        (m[0] * m[4] - m[1] * m[3]) * inv_det,
    ])
}

#[inline]
fn mat3_mul(m: &[f64; 9], v: [f64; 3]) -> [f64; 3] {
    [
        m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
        m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
        m[6] * v[0] + m[7] * v[1] + m[8] * v[2],
    ]
}

const OCT21_OFFSETS: [(isize, isize); 21] = [
    (-2, -1),
    (-2, 0),
    (-2, 1),
    (-1, -2),
    (-1, -1),
    (-1, 0),
    (-1, 1),
    (-1, 2),
    (0, -2),
    (0, -1),
    (0, 0),
    (0, 1),
    (0, 2),
    (1, -2),
    (1, -1),
    (1, 0),
    (1, 1),
    (1, 2),
    (2, -1),
    (2, 0),
    (2, 1),
];

/// Convert normalized `preprocess_data` sensor samples (`(raw - bl) / (max_raw - bl)`)
/// and spatial gains `sgain` into dark-subtracted scene-linear RGB with pre-matrix
/// highlight neutralization and 1-ring / 2-ring fringe cleanup.
///
/// Output pixels are independent of Rayon worker count.
pub(crate) fn render_classic_scene_linear<F>(
    rows: usize,
    cols: usize,
    conv_matrix: &[f64; 9],
    calib: &ClassicPredarkCalib,
    control: Control<'_>,
    sample_and_gain: F,
    out_rgb: &mut [f32],
) -> crate::Result<()>
where
    F: Fn(usize, usize) -> ([f64; 3], [f64; 3]) + Sync,
{
    control.check()?;
    let pixel_count = rows
        .checked_mul(cols)
        .filter(|&n| n.checked_mul(3) == Some(out_rgb.len()))
        .ok_or(crate::Error::InvalidData("invalid classic scene dimensions"))?;
    if pixel_count == 0 {
        return Ok(());
    }

    let unit = calib.unit_counts();
    let rescale: [f64; 3] =
        std::array::from_fn(|c| ((calib.max_raw[c] as f64) - calib.black_level[c]) / unit);
    let sat_adj_norm: [f64; 3] = {
        let sat = calib.ci_sat_counts();
        std::array::from_fn(|c| 1.125 * (sat[c] / unit))
    };
    let fix_ratio = calib.fix_ratio();

    // Neutral sensor vector n = M^-1 * [1, 1, 1] so M * (Y * n) == [Y, Y, Y].
    let neutral_bmt = mat3_inv(conv_matrix)
        .map(|inv| mat3_mul(&inv, [1.0, 1.0, 1.0]))
        .filter(|n| n.iter().all(|&v| v.is_finite() && v > 1e-6));

    let Some(n_vec) = neutral_bmt else {
        // Singular or non-positive neutral calibration: apply dark-subtracted
        // uniform count rescaling without neutralization.
        out_rgb
            .par_chunks_mut(cols * 3)
            .enumerate()
            .for_each(|(row, out_row)| {
                if control.check().is_err() {
                    return;
                }
                for (col, px) in out_row.chunks_exact_mut(3).enumerate() {
                    let (norm, sg) = sample_and_gain(row, col);
                    let bmt = std::array::from_fn(|c| norm[c] * rescale[c] * sg[c]);
                    let rgb = mat3_mul(conv_matrix, bmt);
                    px[0] = rgb[0] as f32;
                    px[1] = rgb[1] as f32;
                    px[2] = rgb[2] as f32;
                }
            });
        control.check()?;
        return Ok(());
    };

    // Pass 1: Per-pixel pre-matrix quartic highlight neutralization in neutral-normalized
    // coordinates q[c] = bmt[c] / n_vec[c], plus full-clip flag (u >= 1).
    let mut q_pass1 = Vec::new();
    q_pass1
        .try_reserve_exact(pixel_count)
        .map_err(|_| crate::Error::Allocation)?;
    q_pass1.resize(pixel_count, [0.0f64; 3]);

    let mut clipped = Vec::new();
    clipped
        .try_reserve_exact(pixel_count)
        .map_err(|_| crate::Error::Allocation)?;
    clipped.resize(pixel_count, 0u8);

    q_pass1
        .par_chunks_mut(cols)
        .zip(clipped.par_chunks_mut(cols))
        .enumerate()
        .for_each(|(row, (q_row, clip_row))| {
            if control.check().is_err() {
                return;
            }
            for col in 0..cols {
                let (norm, sg) = sample_and_gain(row, col);
                let sg_safe: [f64; 3] = std::array::from_fn(|c| {
                    if sg[c].is_finite() && sg[c] > 0.0 {
                        sg[c]
                    } else {
                        1.0
                    }
                });
                let bmt: [f64; 3] = std::array::from_fn(|c| norm[c] * rescale[c] * sg_safe[c]);
                let q: [f64; 3] = std::array::from_fn(|c| bmt[c] / n_vec[c]);

                // Local earliest-saturating layer in neutral units:
                let q_apr = (0..3)
                    .map(|c| (sat_adj_norm[c] * sg_safe[c]) / n_vec[c])
                    .fold(f64::INFINITY, f64::min);
                let q_fix = q_apr * fix_ratio;
                let span = (q_apr - q_fix).max(1e-6);

                let d = [q[0] - q_fix, q[1] - q_fix, q[2] - q_fix];
                let d_min = d[0].min(d[1]).min(d[2]);
                let d_max = d[0].max(d[1]).max(d[2]);
                let e = 0.5 * (d_min + d_max);

                if e <= 0.0 {
                    q_row[col] = q;
                    continue;
                }
                if e >= span {
                    let q_max = q[0].max(q[1]).max(q[2]);
                    q_row[col] = [q_max, q_max, q_max];
                    clip_row[col] = 1;
                } else {
                    let u = (e / span).clamp(0.0, 1.0);
                    let omu = 1.0 - u;
                    let w = (1.0 - omu * omu).powi(2);
                    let q_max = q[0].max(q[1]).max(q[2]);
                    q_row[col] = [
                        q[0] + w * (q_max - q[0]),
                        q[1] + w * (q_max - q[1]),
                        q[2] + w * (q_max - q[2]),
                    ];
                }
            }
        });
    control.check()?;

    // Fast path: if no pixel reached full saturation, neighbor fringe masks are empty.
    if !clipped.iter().any(|&c| c != 0) {
        out_rgb
            .par_chunks_mut(cols * 3)
            .zip(q_pass1.par_chunks(cols))
            .for_each(|(out_row, q_row)| {
                if control.check().is_err() {
                    return;
                }
                for (px, &q) in out_row.chunks_exact_mut(3).zip(q_row.iter()) {
                    let bmt = [q[0] * n_vec[0], q[1] * n_vec[1], q[2] * n_vec[2]];
                    let rgb = mat3_mul(conv_matrix, bmt);
                    px[0] = rgb[0] as f32;
                    px[1] = rgb[1] as f32;
                    px[2] = rgb[2] as f32;
                }
            });
        control.check()?;
        return Ok(());
    }

    // Pass 2: Halo-free 1-ring (50%) and 2-ring octagon (25%) chroma neutralization
    // on unclipped pixels bordering fully clipped regions, followed by camera_to_rgb.
    // Fully clipped pixels remain strictly neutral so adjacent foliage/twigs never
    // bleed color or luminance halos across high-contrast boundaries.
    let rows_i = rows as isize;
    let cols_i = cols as isize;

    out_rgb
        .par_chunks_mut(cols * 3)
        .enumerate()
        .for_each(|(row, out_row)| {
            if control.check().is_err() {
                return;
            }
            let r_i = row as isize;
            let r_lo = row.saturating_sub(1);
            let r_hi = (row + 1).min(rows - 1);
            for (col, px) in out_row.chunks_exact_mut(3).enumerate() {
                let idx = row * cols + col;
                let q = q_pass1[idx];
                let q_final = if clipped[idx] != 0 {
                    q
                } else {
                    let c_lo = col.saturating_sub(1);
                    let c_hi = (col + 1).min(cols - 1);
                    let mut in_ring1 = false;
                    'ring1: for rr in r_lo..=r_hi {
                        let row_clip = &clipped[rr * cols..rr * cols + cols];
                        for &cc in &row_clip[c_lo..=c_hi] {
                            if cc != 0 {
                                in_ring1 = true;
                                break 'ring1;
                            }
                        }
                    }
                    let damp = if in_ring1 {
                        0.5
                    } else {
                        let c_i = col as isize;
                        let mut in_ring2 = false;
                        for &(dr, dc) in &OCT21_OFFSETS {
                            let rr = r_i + dr;
                            let cc = c_i + dc;
                            if rr >= 0
                                && rr < rows_i
                                && cc >= 0
                                && cc < cols_i
                                && clipped[rr as usize * cols + cc as usize] != 0
                            {
                                in_ring2 = true;
                                break;
                            }
                        }
                        if in_ring2 { 0.25 } else { 0.0 }
                    };
                    if damp > 0.0 {
                        let avg = (q[0] + q[1] + q[2]) / 3.0;
                        [
                            q[0] + damp * (avg - q[0]),
                            q[1] + damp * (avg - q[1]),
                            q[2] + damp * (avg - q[2]),
                        ]
                    } else {
                        q
                    }
                };
                let bmt = [
                    q_final[0] * n_vec[0],
                    q_final[1] * n_vec[1],
                    q_final[2] * n_vec[2],
                ];
                let rgb = mat3_mul(conv_matrix, bmt);
                px[0] = rgb[0] as f32;
                px[1] = rgb[1] as f32;
                px[2] = rgb[2] as f32;
            }
        });
    control.check()?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dp1s_iso50_matrix() -> [f64; 9] {
        [
            2.656, -2.482, 0.870, -1.033, 1.964, -0.632, 0.571, -1.964, 2.038,
        ]
    }

    fn dp1s_calib(capture_iso: f64) -> ClassicPredarkCalib {
        ClassicPredarkCalib {
            max_raw: [2983, 3058, 3066],
            dark_level: [1127, 1245, 1229],
            black_level: [1.0, 1.0, 1.0],
            capture_iso,
            sensor_iso: 100.0,
        }
    }

    #[test]
    fn blown_iso50_sky_neutralizes_pink_collapse_while_preserving_midtones() {
        let m = dp1s_iso50_matrix();
        let calib = dp1s_calib(50.0);
        let rows = 8usize;
        let cols = 8usize;

        // Top half: physically clipped sky counts [2205, 2151, 2171] -> old normalized ~[0.739, 0.703, 0.708]
        // Bottom half: unclipped colorful foliage counts [420, 610, 510]
        let raw_counts = |r: usize, _c: usize| -> [f64; 3] {
            if r < 2 {
                [2205.0, 2151.0, 2171.0]
            } else if r == 2 {
                // 1-pixel fringe neighbor with slightly lagging M layer
                [1750.0, 1500.0, 1720.0]
            } else {
                [420.0, 610.0, 510.0]
            }
        };

        let mut out = vec![0.0f32; rows * cols * 3];
        render_classic_scene_linear(
            rows,
            cols,
            &m,
            &calib,
            Control::none(),
            |r, c| {
                let raw = raw_counts(r, c);
                let norm = std::array::from_fn(|k| {
                    (raw[k] - calib.black_level[k]) / (calib.max_raw[k] as f64 - calib.black_level[k])
                });
                (norm, [1.0, 1.0, 1.0])
            },
            &mut out,
        )
        .unwrap();

        // 1. Blown sky pixel (0, 4) must be strictly neutral R == G == B (not pink [0.91, 0.17, 0.49])
        let sky = &out[(0 * cols + 4) * 3..(0 * cols + 4) * 3 + 3];
        assert!(
            (sky[0] - sky[1]).abs() < 1e-5 && (sky[1] - sky[2]).abs() < 1e-5,
            "expected neutral sky, got {sky:?}"
        );
        assert!(sky[1] > 0.55, "expected bright ISO 50 neutral scene value, got {sky:?}");

        // 2. Fringe neighbor row=2 must have dramatically reduced R-G magenta excess compared to raw matrix
        let fringe = &out[(2 * cols + 4) * 3..(2 * cols + 4) * 3 + 3];
        let unit = calib.unit_counts();
        let raw_fringe_rgb = mat3_mul(&m, [1749.0 / unit, 1499.0 / unit, 1719.0 / unit]);
        assert!(
            (fringe[0] - fringe[1]).abs() < 0.35 * (raw_fringe_rgb[0] - raw_fringe_rgb[1]).abs() as f32,
            "expected neighbor fringe suppression: raw={raw_fringe_rgb:?} vs out={fringe:?}"
        );

        // 3. Far unclipped foliage row=7 (outside 2-pixel octagon of r<2) must be untouched
        let leaf = &out[(7 * cols + 4) * 3..(7 * cols + 4) * 3 + 3];
        let expected_leaf = mat3_mul(&m, [419.0 / unit, 609.0 / unit, 509.0 / unit]);
        for k in 0..3 {
            assert!(
                (leaf[k] - expected_leaf[k] as f32).abs() < 1e-6,
                "midtone altered at channel {k}: got {}, expected {}",
                leaf[k],
                expected_leaf[k]
            );
        }
    }

    #[test]
    fn parallel_thread_counts_produce_identical_bits() {
        let m = dp1s_iso50_matrix();
        let calib = dp1s_calib(100.0);
        let rows = 24usize;
        let cols = 24usize;

        let run_with_threads = |threads: usize| -> Vec<f32> {
            let pool = rayon::ThreadPoolBuilder::new()
                .num_threads(threads)
                .build()
                .unwrap();
            let mut out = vec![0.0f32; rows * cols * 3];
            pool.install(|| {
                render_classic_scene_linear(
                    rows,
                    cols,
                    &m,
                    &calib,
                    Control::none(),
                    |r, c| {
                        let base = ((r * 97 + c * 73) % 2300) as f64;
                        let raw = [
                            (base * 1.02).min(2220.0),
                            (base * 0.96).min(2150.0),
                            (base * 0.99).min(2175.0),
                        ];
                        let sg = [
                            1.0 + 0.25 * (r as f64 / rows as f64),
                            1.0 + 0.15 * (c as f64 / cols as f64),
                            1.0 + 0.10 * ((r + c) as f64 / (rows + cols) as f64),
                        ];
                        let norm = std::array::from_fn(|k| {
                            (raw[k] - 1.0) / (calib.max_raw[k] as f64 - 1.0)
                        });
                        (norm, sg)
                    },
                    &mut out,
                )
                .unwrap();
            });
            out
        };

        let ref1 = run_with_threads(1);
        for threads in [2, 4] {
            let cur = run_with_threads(threads);
            assert_eq!(ref1.len(), cur.len());
            for (i, (&a, &b)) in ref1.iter().zip(cur.iter()).enumerate() {
                assert_eq!(
                    a.to_bits(),
                    b.to_bits(),
                    "thread-count divergence at index {i} for {threads} threads: {a} vs {b}"
                );
            }
        }
    }

    #[test]
    fn predark_level_check_rejects_extreme_dark_levels_without_overflow() {
        assert!(is_valid_predark_levels(
            [2983, 3058, 3066],
            [1127, 1245, 1229],
            [1.0, 1.0, 1.0]
        ));
        for (max_raw, dark_level) in [
            ([3000, 3000, 3000], [i32::MAX, 1200, 1200]),
            ([3000, 3000, 3000], [i32::MAX - 99, i32::MAX - 50, i32::MAX]),
            ([u32::MAX, u32::MAX, u32::MAX], [i32::MAX, i32::MAX, i32::MAX]),
            ([u32::MAX, 3000, 3000], [1200, 1200, 1200]),
            ([3000, 3000, 3000], [i32::MIN, 0, 100]),
            ([1250, 3000, 3000], [1200, 1200, 1200]),
        ] {
            assert!(
                !is_valid_predark_levels(max_raw, dark_level, [1.0, 1.0, 1.0]),
                "unexpectedly accepted max_raw={max_raw:?} dark_level={dark_level:?}"
            );
        }
    }

    #[cfg(not(target_arch = "wasm32"))]
    #[test]
    fn capture_iso_reader_falls_back_to_loaded_prop_iso() {
        let mut pool = Vec::new();
        let k_off = 0u32;
        for u in "ISO".encode_utf16().chain(std::iter::once(0)) {
            pool.extend_from_slice(&u.to_le_bytes());
        }
        let v_off = (pool.len() / 2) as u32;
        for u in "50".encode_utf16().chain(std::iter::once(0)) {
            pool.extend_from_slice(&u.to_le_bytes());
        }
        let mut secp = Vec::new();
        secp.extend_from_slice(b"SECp");
        for word in [0x0002_0000u32, 1, 0, 0, (pool.len() / 2) as u32, k_off, v_off] {
            secp.extend_from_slice(&word.to_le_bytes());
        }
        secp.extend_from_slice(&pool);

        let mut container = Vec::new();
        container.extend_from_slice(b"FOVb");
        container.extend_from_slice(&0x0004_0000u32.to_le_bytes());
        container.extend_from_slice(&[0u8; 16]);
        let prop_offset = container.len() as u32;
        container.extend_from_slice(&secp);
        let dir_offset = container.len() as u32;
        container.extend_from_slice(b"SECd");
        container.extend_from_slice(&0x0002_0000u32.to_le_bytes());
        container.extend_from_slice(&1u32.to_le_bytes());
        container.extend_from_slice(&prop_offset.to_le_bytes());
        container.extend_from_slice(&(secp.len() as u32).to_le_bytes());
        container.extend_from_slice(b"PROP");
        container.extend_from_slice(&dir_offset.to_le_bytes());

        unsafe {
            let file = crate::sysabi::tmpfile();
            assert!(!file.is_null());
            assert_eq!(
                crate::sysabi::fwrite(container.as_ptr().cast(), 1, container.len(), file),
                container.len()
            );
            let x3f = crate::new_from_file(file.cast(), Control::none()).unwrap();
            let prop = crate::x3f_get_prop(x3f);
            assert!(!prop.is_null());
            crate::load_data(x3f, prop, Control::none()).unwrap();
            let iso = read_loaded_capture_iso(x3f);
            assert_eq!(iso, Some(50.0));
            assert!((dp1s_calib(iso.unwrap()).fix_ratio() - 0.8).abs() < 1e-12);
            crate::x3f_delete(x3f);
            crate::sysabi::fclose(file);
        }
    }
}
