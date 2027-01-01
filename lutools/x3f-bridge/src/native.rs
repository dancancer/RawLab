use crate::native_settings::MerrillSettings;
use std::{ffi::CString, path::Path, ptr, sync::atomic::AtomicBool};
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

/// Pixels, width, height, and which white balance replaced an unusable setting.
type Rendered = (Vec<f32>, u32, u32, Option<String>);

fn format_wb_substitution((recorded, used): (String, String)) -> String {
    format!("White balance {recorded:?} has no calibration in this file; rendered with {used:?}")
}

fn render_attempt(
    path: &Path,
    color_mode: Option<sys::ColorMode>,
    spp_denoise: bool,
    rgb_chroma_lut: bool,
    adjustments: Option<&sys::MerrillAdjustments>,
    cancel: &AtomicBool,
) -> Result<Rendered, sys::Error> {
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
    let substitution =
        unsafe { sys::wb_substitution(reader.raw) }?.map(format_wb_substitution);
    let mut area = Area(sys::x3f_area16_t::default());
    let mut levels = sys::x3f_image_levels_t::default();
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
            ptr::null_mut(),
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
    Ok((pixels, image.columns, image.rows, substitution))
}

pub fn render(
    path: &Path,
    merrill: Option<&MerrillSettings>,
    cancel: &AtomicBool,
) -> Result<Rendered, sys::Error> {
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

pub fn read_classic_probe(
    path: &Path,
    cancel: &AtomicBool,
) -> Result<(Option<f64>, bool, Option<String>), sys::Error> {
    let control = Control::new(cancel);
    let reader = open(path, control)?;
    let mut iso = None;
    let mut is_true_engine = false;
    let substitution = unsafe {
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
        let substitution = sys::wb_substitution(reader.raw)?.map(format_wb_substitution);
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
        substitution
    };
    Ok((iso, is_true_engine, substitution))
}

#[cfg(test)]
mod wb_tests;
