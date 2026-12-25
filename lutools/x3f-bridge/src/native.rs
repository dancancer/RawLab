use crate::native_settings::MerrillSettings;
use std::{
    ffi::{c_char, CStr},
    path::Path,
    ptr,
    sync::atomic::AtomicBool,
};
use x3f_sys::{self as sys, Control};

struct Reader {
    file: *mut libc::FILE,
    raw: *mut sys::x3f_t,
}
impl Drop for Reader {
    fn drop(&mut self) {
        unsafe {
            if !self.raw.is_null() {
                sys::x3f_delete(self.raw);
            }
            libc::fclose(self.file);
        }
    }
}
struct Area(sys::x3f_area16_t);
impl Drop for Area {
    fn drop(&mut self) {
        unsafe {
            libc::free(self.0.buf.cast());
        }
    }
}

fn open(path: &Path, control: Control<'_>) -> Result<Reader, sys::Error> {
    control.check()?;
    #[cfg(not(windows))]
    let file = {
        use std::ffi::CString;
        #[cfg(unix)]
        use std::os::unix::ffi::OsStrExt;
        let path = CString::new(path.as_os_str().as_bytes())
            .map_err(|_| sys::Error::InvalidData("path contains NUL"))?;
        unsafe { libc::fopen(path.as_ptr(), c"rb".as_ptr()) }
    };
    #[cfg(windows)]
    let file = {
        use std::os::windows::ffi::OsStrExt;
        let mut path: Vec<u16> = path.as_os_str().encode_wide().collect();
        if path.contains(&0) {
            return Err(sys::Error::InvalidData("path contains NUL"));
        }
        path.push(0);
        unsafe extern "C" {
            fn _wfopen(path: *const u16, mode: *const u16) -> *mut libc::FILE;
        }
        unsafe { _wfopen(path.as_ptr(), [b'r' as u16, b'b' as u16, 0].as_ptr()) }
    };
    if file.is_null() {
        return Err(std::io::Error::last_os_error().into());
    }
    let mut reader = Reader {
        file,
        raw: ptr::null_mut(),
    };
    reader.raw = unsafe { sys::new_from_file(file.cast(), control) }?;
    if reader.raw.is_null() {
        return Err(sys::Error::InvalidData("missing X3F reader"));
    }
    Ok(reader)
}

fn wb_alias(wb: &CStr) -> Option<&'static CStr> {
    match wb.to_bytes() {
        b"Shadow" => Some(c"Shade"),
        b"Shade" => Some(c"Shadow"),
        b"Florescent" => Some(c"Fluorescent"),
        b"Fluorescent" => Some(c"Florescent"),
        b"AutoLSP" => Some(c"Auto"),
        b"Daylight" => Some(c"Sunlight"),
        b"Sunlight" => Some(c"Daylight"),
        _ => None,
    }
}

unsafe fn camf_supports_wb(raw: *mut sys::x3f_t, wb: *mut c_char) -> bool {
    if wb.is_null() {
        return false;
    }
    let mut gain = [0.0_f64; 3];
    let mut bmt_to_xyz = [0.0_f64; 9];
    unsafe {
        sys::x3f_get_gain(raw, wb, gain.as_mut_ptr()) != 0
            && sys::x3f_get_bmt_to_xyz(raw, wb, bmt_to_xyz.as_mut_ptr()) != 0
    }
}

unsafe fn resolve_effective_wb(raw: *mut sys::x3f_t) -> *mut c_char {
    let current = unsafe { sys::x3f_get_wb(raw) };
    if !current.is_null() && unsafe { camf_supports_wb(raw, current) } {
        return ptr::null_mut();
    }
    if !current.is_null() {
        if let Some(alias) = wb_alias(unsafe { CStr::from_ptr(current) }) {
            let ptr = alias.as_ptr().cast_mut();
            if unsafe { camf_supports_wb(raw, ptr) } {
                return ptr;
            }
        }
    }
    for fallback in [c"Auto", c"Sunlight", c"Daylight", c"Custom"] {
        let ptr = fallback.as_ptr().cast_mut();
        if unsafe { camf_supports_wb(raw, ptr) } {
            return ptr;
        }
    }
    for list in [
        c"WhiteBalanceGains",
        c"DP1_WhiteBalanceGains",
        c"WhiteBalanceIlluminants",
    ] {
        let mut names: *mut *mut c_char = ptr::null_mut();
        let mut values: *mut *mut c_char = ptr::null_mut();
        let mut num: libc::c_uint = 0;
        if unsafe {
            sys::x3f_get_camf_property_list(
                raw,
                list.as_ptr().cast_mut(),
                &mut names,
                &mut values,
                &mut num,
            )
        } != 0
            && !names.is_null()
            && num > 0
        {
            for i in 0..num as usize {
                let candidate = unsafe { *names.add(i) };
                if !candidate.is_null() && unsafe { camf_supports_wb(raw, candidate) } {
                    return candidate;
                }
            }
        }
    }
    ptr::null_mut()
}

fn render_attempt(
    path: &Path,
    color_mode: Option<sys::ColorMode>,
    spp_denoise: bool,
    rgb_chroma_lut: bool,
    adjustments: Option<&sys::MerrillAdjustments>,
    cancel: &AtomicBool,
) -> Result<(Vec<f32>, u32, u32), sys::Error> {
    let control = Control::new(cancel).with_denoise_backend(sys::DenoiseBackend::Cpu);
    let control = match adjustments {
        Some(adj) => control.with_merrill_adjustments(adj),
        None => control,
    };
    let reader = open(path, control)?;
    unsafe {
        for entry in [
            sys::x3f_get_camf(reader.raw),
            sys::x3f_get_prop(reader.raw),
            sys::x3f_get_thumb_jpeg(reader.raw),
            sys::x3f_get_raw(reader.raw),
        ] {
            if !entry.is_null() {
                sys::load_data(reader.raw, entry, control)?;
            }
        }
    }
    let mut area = Area(sys::x3f_area16_t::default());
    let mut levels = sys::x3f_image_levels_t::default();
    let effective_wb = unsafe { resolve_effective_wb(reader.raw) };
    unsafe {
        sys::get_image_controlled(
            reader.raw,
            &mut area.0,
            &mut levels,
            sys::x3f_color_encoding_e_SRGB,
            1,
            1,
            10,
            i32::from((*reader.raw).header.version < 0x40000),
            effective_wb,
            sys::ProcessingOptions {
                color_mode,
                spp_denoise,
                rgb_chroma_lut: Some(rgb_chroma_lut),
                ..Default::default()
            },
            control,
        )?;
    }
    let image = &area.0;
    if image.channels != 3
        || image.columns == 0
        || image.rows == 0
        || image.data.is_null()
        || u64::from(image.columns) * u64::from(image.rows) > crate::MAX_SOURCE_PIXELS
        || u64::from(image.row_stride) < u64::from(image.columns) * 3
    {
        return Err(sys::Error::InvalidData("invalid native X3F dimensions"));
    }
    let mut pixels = Vec::new();
    pixels
        .try_reserve_exact(image.columns as usize * image.rows as usize * 3)
        .map_err(|_| sys::Error::Allocation)?;
    for y in 0..image.rows as usize {
        control.check()?;
        let row = unsafe {
            std::slice::from_raw_parts(
                image.data.add(y * image.row_stride as usize),
                image.columns as usize * 3,
            )
        };
        pixels.extend(row.iter().map(|v| *v as f32 / 65535.0));
    }
    Ok((pixels, image.columns, image.rows))
}

pub fn render(
    path: &Path,
    merrill: Option<&MerrillSettings>,
    cancel: &AtomicBool,
) -> Result<(Vec<f32>, u32, u32), sys::Error> {
    if let Some(settings) = merrill {
        match render_attempt(
            path,
            Some(settings.color_mode),
            true,
            false,
            Some(&settings.adjustments),
            cancel,
        ) {
            Err(sys::Error::InvalidData(_)) => {
                // Fall back to the native Merrill color-mode renderer when SPP denoise
                // does not admit FPN/denoise-bypass or non-HI resolutions, then to universal
                // CAMF sRGB if a color-mode table is unavailable.
                match render_attempt(path, Some(settings.color_mode), false, true, None, cancel) {
                    Err(sys::Error::InvalidData(_)) => {
                        render_attempt(path, None, false, true, None, cancel)
                    }
                    other => other,
                }
            }
            other => other,
        }
    } else {
        match render_attempt(path, Some(sys::ColorMode::AsShot), false, true, None, cancel) {
            Err(sys::Error::InvalidData(_)) => render_attempt(path, None, false, true, None, cancel),
            other => other,
        }
    }
}

unsafe fn has_camf_prop_list(raw: *mut sys::x3f_t, key: &std::ffi::CStr) -> bool {
    let mut names: *mut *mut std::ffi::c_char = ptr::null_mut();
    let mut values: *mut *mut std::ffi::c_char = ptr::null_mut();
    let mut num: libc::c_uint = 0;
    unsafe {
        sys::x3f_get_camf_property_list(
            raw,
            key.as_ptr().cast_mut(),
            &mut names,
            &mut values,
            &mut num,
        ) != 0
    }
}

pub fn read_classic_probe(path: &Path, cancel: &AtomicBool) -> Result<(Option<f64>, bool), sys::Error> {
    let control = Control::new(cancel);
    let reader = open(path, control)?;
    let mut iso = None;
    let mut is_true_engine = false;
    unsafe {
        let camf = sys::x3f_get_camf(reader.raw);
        if !camf.is_null() {
            sys::load_data(reader.raw, camf, control)?;
            let has_cc = has_camf_prop_list(reader.raw, c"WhiteBalanceColorCorrections")
                || has_camf_prop_list(reader.raw, c"DP1_WhiteBalanceColorCorrections");
            let has_gains = has_camf_prop_list(reader.raw, c"WhiteBalanceGains")
                || has_camf_prop_list(reader.raw, c"DP1_WhiteBalanceGains");
            is_true_engine = has_cc && has_gains;
            let mut capture = 0.0_f64;
            if sys::x3f_get_camf_float(reader.raw, c"CaptureISO".as_ptr().cast_mut(), &mut capture)
                != 0
                && capture.is_finite()
                && capture > 0.0
            {
                iso = Some(capture);
            }
        }
        if iso.is_none() {
            let prop = sys::x3f_get_prop(reader.raw);
            if !prop.is_null() {
                sys::load_data(reader.raw, prop, control)?;
                let mut value = ptr::null_mut();
                if sys::x3f_get_prop_entry(reader.raw, c"ISO".as_ptr().cast_mut(), &mut value) != 0
                    && !value.is_null()
                {
                    if let Ok(text) = std::ffi::CStr::from_ptr(value).to_str() {
                        if let Ok(parsed) = text.trim().parse::<f64>() {
                            if parsed.is_finite() && parsed > 0.0 {
                                iso = Some(parsed);
                            }
                        }
                    }
                }
            }
        }
    }
    Ok((iso, is_true_engine))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wb_alias_maps_known_sigma_variants() {
        assert_eq!(wb_alias(c"Shadow"), Some(c"Shade"));
        assert_eq!(wb_alias(c"Shade"), Some(c"Shadow"));
        assert_eq!(wb_alias(c"Florescent"), Some(c"Fluorescent"));
        assert_eq!(wb_alias(c"AutoLSP"), Some(c"Auto"));
        assert_eq!(wb_alias(c"Daylight"), Some(c"Sunlight"));
        assert_eq!(wb_alias(c"Sunlight"), Some(c"Daylight"));
        assert_eq!(wb_alias(c"ColorTemp"), None);
    }

    fn encode_camf_property_list(list_name: &str, entries: &[(&str, &str)]) -> Vec<u8> {
        let mut name_bytes = list_name.as_bytes().to_vec();
        name_bytes.push(0);
        let name_offset = 20_u32;
        let value_offset = name_offset + name_bytes.len() as u32;
        let string_offset = value_offset + 8 + (entries.len() as u32) * 8;

        let mut pool = Vec::new();
        let mut pairs = Vec::with_capacity(entries.len());
        for (k, v) in entries {
            let ko = pool.len() as u32;
            pool.extend_from_slice(k.as_bytes());
            pool.push(0);
            let vo = pool.len() as u32;
            pool.extend_from_slice(v.as_bytes());
            pool.push(0);
            pairs.push((ko, vo));
        }

        let entry_size = string_offset + pool.len() as u32;
        let mut out = Vec::with_capacity(entry_size as usize);
        out.extend_from_slice(b"CMbP");
        out.extend_from_slice(&0x10000_u32.to_le_bytes());
        out.extend_from_slice(&entry_size.to_le_bytes());
        out.extend_from_slice(&name_offset.to_le_bytes());
        out.extend_from_slice(&value_offset.to_le_bytes());
        out.extend_from_slice(&name_bytes);
        out.extend_from_slice(&(entries.len() as u32).to_le_bytes());
        out.extend_from_slice(&string_offset.to_le_bytes());
        for (ko, vo) in pairs {
            out.extend_from_slice(&ko.to_le_bytes());
            out.extend_from_slice(&vo.to_le_bytes());
        }
        out.extend_from_slice(&pool);
        out
    }

    fn encode_camf_float_matrix(name: &str, dims: &[u32], values: &[f32]) -> Vec<u8> {
        let mut name_bytes = name.as_bytes().to_vec();
        name_bytes.push(0);
        let name_offset = 20_u32;
        let value_offset = name_offset + name_bytes.len() as u32;
        let data_offset = value_offset + 12 + (dims.len() as u32) * 12;
        let entry_size = data_offset + (values.len() as u32) * 4;
        let mut out = Vec::with_capacity(entry_size as usize);
        out.extend_from_slice(b"CMbM");
        out.extend_from_slice(&0x10000_u32.to_le_bytes());
        out.extend_from_slice(&entry_size.to_le_bytes());
        out.extend_from_slice(&name_offset.to_le_bytes());
        out.extend_from_slice(&value_offset.to_le_bytes());
        out.extend_from_slice(&name_bytes);
        out.extend_from_slice(&3_u32.to_le_bytes());
        out.extend_from_slice(&(dims.len() as u32).to_le_bytes());
        out.extend_from_slice(&data_offset.to_le_bytes());
        for (idx, &size) in dims.iter().enumerate() {
            out.extend_from_slice(&size.to_le_bytes());
            out.extend_from_slice(&name_offset.to_le_bytes());
            out.extend_from_slice(&(idx as u32).to_le_bytes());
        }
        for &v in values {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out
    }

    fn build_synthetic_merrill_x3f_with_camf_entries(
        header_wb: &str,
        lists: &[(&str, &[(&str, &str)])],
        matrices: &[(&str, &[u32])],
    ) -> Vec<u8> {
        const GAIN_VEC: [f32; 3] = [1.0, 1.0, 1.0];
        const IDENTITY_3X3: [f32; 9] = [1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0];
        let mut plain_camf = Vec::new();
        for (list_name, entries) in lists {
            plain_camf.extend_from_slice(&encode_camf_property_list(list_name, entries));
        }
        for (mat_name, dims) in matrices {
            let vals: &[f32] = if dims.len() == 1 { &GAIN_VEC } else { &IDENTITY_3X3 };
            plain_camf.extend_from_slice(&encode_camf_float_matrix(mat_name, dims, vals));
        }

        let crypt_key: u32 = 0x1234_5678;
        let mut key = crypt_key;
        let mut encrypted = Vec::with_capacity(plain_camf.len());
        for byte in plain_camf {
            key = key.wrapping_mul(1597).wrapping_add(51749) % 244944;
            let tmp = ((key as i64) * 301_593_171_i64 >> 24) as u32;
            let a = (key << 8).wrapping_sub(tmp);
            let mix = ((a >> 1).wrapping_add(tmp)) >> 17;
            encrypted.push(byte ^ mix as u8);
        }

        let mut secc = Vec::with_capacity(28 + encrypted.len());
        secc.extend_from_slice(b"SECc");
        for word in [0x0002_0000_u32, 2, 0, 0, 0, crypt_key] {
            secc.extend_from_slice(&word.to_le_bytes());
        }
        secc.extend_from_slice(&encrypted);

        let mut container = vec![0_u8; 424];
        container[..4].copy_from_slice(b"FOVb");
        container[4..8].copy_from_slice(&0x0003_0000_u32.to_le_bytes());
        container[28..32].copy_from_slice(&4704_u32.to_le_bytes());
        container[32..36].copy_from_slice(&3136_u32.to_le_bytes());
        let wb_bytes = header_wb.as_bytes();
        container[40..40 + wb_bytes.len()].copy_from_slice(wb_bytes);
        container[72..79].copy_from_slice(b"Neutral");

        let camf_offset = container.len() as u32;
        container.extend_from_slice(&secc);
        let dir_offset = container.len() as u32;
        container.extend_from_slice(b"SECd");
        container.extend_from_slice(&0x0002_0000_u32.to_le_bytes());
        container.extend_from_slice(&1_u32.to_le_bytes());
        container.extend_from_slice(&camf_offset.to_le_bytes());
        container.extend_from_slice(&(secc.len() as u32).to_le_bytes());
        container.extend_from_slice(b"CAMF");
        container.extend_from_slice(&dir_offset.to_le_bytes());
        container
    }

    #[test]
    fn resolve_effective_wb_exercises_real_x3f_sys_camf_parser() {
        const D1: &[u32] = &[3];
        const D2: &[u32] = &[3, 3];
        let dir = std::env::temp_dir().join(format!(
            "rawlab-x3f-camf-wb-{}",
            std::process::id()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let cancel = AtomicBool::new(false);
        let std_mats: &[(&str, &[u32])] = &[("GAIN", D1), ("CC", D2)];
        let cases: &[(&str, &[(&str, &[(&str, &str)])], &[(&str, &[u32])], Option<&str>)] = &[
            (
                "Auto",
                &[
                    ("WhiteBalanceGains", &[("Auto", "GAIN"), ("Sunlight", "GAIN"), ("Shade", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Auto", "CC"), ("Sunlight", "CC"), ("Shade", "CC")]),
                ],
                std_mats,
                None,
            ),
            (
                "Daylight",
                &[
                    ("WhiteBalanceGains", &[("Sunlight", "GAIN"), ("Shade", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Sunlight", "CC"), ("Shade", "CC")]),
                ],
                std_mats,
                None,
            ),
            (
                "Sunlight",
                &[
                    ("WhiteBalanceGains", &[("Daylight", "GAIN"), ("Shade", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Daylight", "CC"), ("Shade", "CC")]),
                ],
                std_mats,
                Some("Daylight"),
            ),
            (
                "ColorTemp",
                &[
                    ("WhiteBalanceGains", &[("Daylight", "GAIN"), ("Shade", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Daylight", "CC"), ("Shade", "CC")]),
                ],
                std_mats,
                Some("Daylight"),
            ),
            (
                "Custom",
                &[
                    ("WhiteBalanceGains", &[("Custom", "MISSING_GAIN"), ("Auto", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Custom", "CC"), ("Auto", "CC")]),
                ],
                std_mats,
                Some("Auto"),
            ),
            (
                "Custom",
                &[
                    ("WhiteBalanceGains", &[("Custom", "GAIN"), ("Auto", "GAIN")]),
                    ("DP1_WhiteBalanceColorCorrections", &[("Auto", "CC")]),
                ],
                std_mats,
                Some("Auto"),
            ),
            (
                "Shadow",
                &[
                    ("WhiteBalanceGains", &[("Auto", "GAIN"), ("Sunlight", "GAIN"), ("Shade", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Auto", "CC"), ("Sunlight", "CC"), ("Shade", "CC")]),
                ],
                std_mats,
                Some("Shade"),
            ),
            (
                "Florescent",
                &[
                    ("WhiteBalanceGains", &[("Auto", "GAIN"), ("Fluorescent", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Auto", "CC"), ("Fluorescent", "CC")]),
                ],
                std_mats,
                Some("Fluorescent"),
            ),
            (
                "AutoLSP",
                &[
                    ("WhiteBalanceGains", &[("Auto", "GAIN"), ("Sunlight", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Auto", "CC"), ("Sunlight", "CC")]),
                ],
                std_mats,
                Some("Auto"),
            ),
            (
                "ColorTemp",
                &[
                    ("WhiteBalanceGains", &[("Auto", "GAIN"), ("Sunlight", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Auto", "CC"), ("Sunlight", "CC")]),
                ],
                std_mats,
                Some("Auto"),
            ),
            (
                "Monochrome",
                &[
                    ("WhiteBalanceGains", &[("Sunlight", "GAIN"), ("Shade", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Sunlight", "CC"), ("Shade", "CC")]),
                ],
                std_mats,
                Some("Sunlight"),
            ),
            (
                "ColorTemp",
                &[
                    ("WhiteBalanceGains", &[("Overcast", "GAIN"), ("Shade", "GAIN")]),
                    ("WhiteBalanceColorCorrections", &[("Overcast", "CC"), ("Shade", "CC")]),
                ],
                std_mats,
                Some("Overcast"),
            ),
            (
                "ColorTemp",
                &[
                    ("DP1_WhiteBalanceGains", &[("Sunlight", "GAIN"), ("Shade", "GAIN")]),
                    ("DP1_WhiteBalanceColorCorrections", &[("Sunlight", "CC"), ("Shade", "CC")]),
                ],
                std_mats,
                Some("Sunlight"),
            ),
            (
                "Shadow",
                &[
                    ("WhiteBalanceIlluminants", &[("Shade", "CC"), ("Auto", "CC")]),
                    ("WhiteBalanceCorrections", &[("Shade", "CC"), ("Auto", "CC")]),
                ],
                &[("CC", D2)],
                Some("Shade"),
            ),
            ("ColorTemp", &[("OtherCameraProps", &[("Model", "DP2M")])], &[], None),
        ];
        for (idx, (header_wb, lists, matrices, expected)) in cases.iter().enumerate() {
            let path = dir.join(format!("case-{idx}.x3f"));
            let data = build_synthetic_merrill_x3f_with_camf_entries(header_wb, lists, matrices);
            std::fs::write(&path, &data).unwrap();
            let control = Control::new(&cancel);
            let reader = open(&path, control).expect("synthetic X3F opens via x3f-sys");
            unsafe {
                let camf = sys::x3f_get_camf(reader.raw);
                assert!(!camf.is_null(), "CAMF directory entry present");
                sys::load_data(reader.raw, camf, control).expect("synthetic CAMF decodes");
                let resolved = resolve_effective_wb(reader.raw);
                let actual = if resolved.is_null() {
                    None
                } else {
                    Some(CStr::from_ptr(resolved).to_str().unwrap())
                };
                assert_eq!(
                    actual, *expected,
                    "case={idx} header_wb={header_wb} lists={lists:?}"
                );
            }
            let _ = std::fs::remove_file(&path);
        }
        let _ = std::fs::remove_dir_all(&dir);
    }
}
