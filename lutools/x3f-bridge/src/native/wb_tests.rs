//! White balance names of small synthetic Merrill files, up to the finished pixels.

use super::*;
use std::{
    ffi::CStr,
    sync::atomic::{AtomicUsize, Ordering},
};

mod synthetic_photo;
use synthetic_photo::*;

/// The smallest size that passes every stage of the SPP renderer.
const SPP: Size = [336, 656];

/// A file with this content that is removed again when the test ends.
struct TempFile(std::path::PathBuf);
impl TempFile {
    fn new(data: &[u8]) -> Self {
        static COUNT: AtomicUsize = AtomicUsize::new(0);
        let path = std::env::temp_dir().join(format!(
            "rawlab-x3f-wb-{}-{}.x3f",
            std::process::id(),
            COUNT.fetch_add(1, Ordering::Relaxed)
        ));
        std::fs::write(&path, data).unwrap();
        Self(path)
    }
}
impl Drop for TempFile {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

type Lists<'a> = &'a [(&'a str, &'a [(&'a str, &'a str)])];

/// The name every step renders with, and the substitution that is reported.
fn resolved_wb(
    model: &str,
    header_wb: &str,
    lists: Lists<'_>,
    camera_code: Option<u32>,
) -> (String, Result<Option<(String, String)>, String>) {
    let mut camf = Vec::new();
    for (name, entries) in lists {
        camf.extend(camf_property_list(name, entries));
    }
    camf.extend(camf_floats("GAIN", &[3], &[1.0; 3]));
    camf.extend(camf_floats("CC", &[3, 3], &NEUTRAL));
    if let Some(code) = camera_code {
        camf.extend(camf_matrix("WhiteBalance", 1, &[1], &code.to_le_bytes()));
    }
    let sections = [
        (b"PROP", camera_section(model)),
        (b"CAMF", camf_section(&camf)),
    ];
    let file = TempFile::new(&x3f_file(SMALL, header_wb, &sections));
    let cancel = AtomicBool::new(false);
    let control = Control::new(&cancel);
    let reader = open(&file.0, control).expect("synthetic X3F opens");
    unsafe {
        for entry in [sys::x3f_get_prop(reader.raw), sys::x3f_get_camf(reader.raw)] {
            sys::load_data(reader.raw, entry, control).expect("synthetic section decodes");
        }
        let used = CStr::from_ptr(sys::x3f_get_wb(reader.raw));
        (
            used.to_str().unwrap().to_owned(),
            sys::wb_substitution(reader.raw).map_err(|e| e.to_string()),
        )
    }
}

const EXPOSURE_AND_SATURATION: &[(u8, f32)] = &[(1, 1.0), (5, 1.0)];

fn decoded(header_wb: &str, saved: &[(u8, f32)]) -> Result<crate::Decoded, String> {
    let file = TempFile::new(&merrill_photo(SPP, header_wb, saved));
    crate::decode(&file.0, 2, 1, &AtomicBool::new(false))
}

#[test]
fn both_spellings_give_the_same_pixels_with_and_without_saved_adjustments() {
    let auto = decoded("Auto", &[]).unwrap();
    assert_eq!(auto.4, 2, "the ramp must reach the extended highlights");
    for (in_file, spelling) in [("Shade", "Shadow"), ("Fluorescent", "Florescent")] {
        let reference = decoded(in_file, &[]).unwrap();
        let adjusted = decoded(in_file, EXPOSURE_AND_SATURATION).unwrap();
        assert_ne!(reference.0, auto.0, "{in_file} must not look like Auto");
        assert_ne!(
            reference.0, adjusted.0,
            "saved adjustments must take effect"
        );
        for (saved, expected) in [(&[][..], &reference), (EXPOSURE_AND_SATURATION, &adjusted)] {
            let actual = decoded(spelling, saved).unwrap();
            assert!(
                actual == *expected,
                "{spelling} differs from {in_file} ({saved:?})"
            );
            assert_eq!(actual.5, None, "a spelling is not a substitution");
        }
    }
}

#[test]
fn replaced_setting_renders_as_auto_and_stays_readable_after_success() {
    let auto = decoded("Auto", &[]).unwrap();
    let file = TempFile::new(&merrill_photo(SPP, "ColorTemp", &[]));
    let path = CString::new(file.0.to_str().unwrap()).unwrap();
    unsafe {
        let mut output: crate::RawlabX3fImage = std::mem::zeroed();
        let handle = crate::rawlab_x3f_create();
        let status =
            crate::rawlab_x3f_decode(handle, path.as_ptr(), 2, 1, ptr::null(), &mut output);
        assert_eq!(status, 0);
        assert_eq!(
            CStr::from_ptr(crate::rawlab_x3f_error(handle))
                .to_str()
                .unwrap(),
            "White balance \"ColorTemp\" has no calibration in this file; rendered with \"Auto\""
        );
        let samples = output.width as usize * output.height as usize * 3;
        assert!(std::slice::from_raw_parts(output.pixels, samples) == auto.0);
        crate::rawlab_x3f_free(handle);
    }
}

#[test]
fn resolved_name_is_the_setting_its_other_spelling_or_a_reported_neutral() {
    const MERRILL: &str = "SIGMA DP2 Merrill";
    let gains = "WhiteBalanceGains";
    let matrices = "WhiteBalanceColorCorrections";
    // Header name, names with both gain and matrix, name used, and whether it is reported.
    for (header_wb, in_file, used, reported) in [
        ("Auto", &["Sunlight", "Auto"][..], "Auto", false),
        ("Shadow", &["Auto", "Shade"], "Shade", false),
        ("Shade", &["Auto", "Shadow"], "Shadow", false),
        ("Shadow", &["Shade", "Shadow"], "Shadow", false),
        ("Florescent", &["Auto", "Fluorescent"], "Fluorescent", false),
        ("Fluorescent", &["Auto", "Florescent"], "Florescent", false),
        ("Sunlight", &["Auto", "Daylight"], "Daylight", false),
        ("Daylight", &["Auto", "Sunlight"], "Daylight", false),
        ("AutoLSP", &["Auto", "AutoLSP"], "AutoLSP", false),
        ("AutoLSP", &["Sunlight", "Auto"], "Auto", true),
        (
            "ColorTemp",
            &["Incandescent", "Sunlight", "Auto"],
            "Auto",
            true,
        ),
        (
            "Monochrome",
            &["Flash", "Daylight", "Sunlight"],
            "Sunlight",
            true,
        ),
        ("Unknown", &["Custom", "Daylight"], "Daylight", true),
        ("Shadow", &["Overcast", "Auto"], "Auto", true),
    ] {
        let list = |target| {
            in_file
                .iter()
                .map(|&name| (name, target))
                .collect::<Vec<_>>()
        };
        let lists = [(gains, &list("GAIN")[..]), (matrices, &list("CC")[..])];
        let expected = reported.then(|| (header_wb.to_owned(), used.to_owned()));
        assert_eq!(
            resolved_wb(MERRILL, header_wb, &lists, None),
            (used.to_owned(), Ok(expected)),
            "{header_wb} with {in_file:?}"
        );
    }
}

#[test]
fn settings_without_a_defined_replacement_fail_with_a_clear_reason() {
    let missing = || Err("invalid X3F data: missing white-balance calibration".to_owned());
    for (model, header_wb, lists) in [
        // Gain or matrix missing, or only settings that say nothing about the light.
        (
            "SIGMA DP2 Merrill",
            "ColorTemp",
            &[("WhiteBalanceGains", &[("Auto", "GAIN")][..])][..],
        ),
        (
            "SIGMA DP2 Merrill",
            "ColorTemp",
            &[
                (
                    "WhiteBalanceGains",
                    &[("Incandescent", "GAIN"), ("Custom", "GAIN")],
                ),
                (
                    "WhiteBalanceColorCorrections",
                    &[("Incandescent", "CC"), ("Custom", "CC")],
                ),
            ],
        ),
        // Classic with no neutral calibration tables still fails cleanly.
        (
            "SIGMA DP1S",
            "Monochrome",
            &[
                ("DP1_WhiteBalanceGains", &[("Incandescent", "GAIN")]),
                (
                    "DP1_WhiteBalanceColorCorrections",
                    &[("Incandescent", "CC")],
                ),
            ],
        ),
        // Classic with no calibration tables at all (like Polaroid x530) fails cleanly.
        ("SIGMA DP1S", "Monochrome", &[]),
    ] {
        assert_eq!(
            resolved_wb(model, header_wb, lists, None),
            (header_wb.to_owned(), missing())
        );
    }
}

#[test]
fn classic_dp1s_monochrome_substitutes_auto_and_reports_note() {
    let dp1_lists: Lists<'_> = &[
        (
            "DP1_WhiteBalanceGains",
            &[("Auto", "GAIN"), ("Sunlight", "GAIN")],
        ),
        (
            "DP1_WhiteBalanceColorCorrections",
            &[("Auto", "CC"), ("Sunlight", "CC")],
        ),
    ];
    assert_eq!(
        resolved_wb("SIGMA DP1S", "Monochrome", dp1_lists, None),
        (
            "Auto".to_owned(),
            Ok(Some(("Monochrome".to_owned(), "Auto".to_owned())))
        )
    );
    assert_eq!(
        resolved_wb("SIGMA DP1S", "Sunlight", dp1_lists, None),
        ("Sunlight".to_owned(), Ok(None))
    );

    let auto_file = TempFile::new(&classic_dp1s_photo(SMALL, "Auto", true));
    let auto = crate::decode(&auto_file.0, 0, 1, &AtomicBool::new(false)).unwrap();
    assert_eq!(auto.5, None, "calibrated Classic Auto needs no substitution");

    let mono_file = TempFile::new(&classic_dp1s_photo(SMALL, "Monochrome", true));
    let mono_path = CString::new(mono_file.0.to_str().unwrap()).unwrap();
    unsafe {
        let mut output: crate::RawlabX3fImage = std::mem::zeroed();
        let handle = crate::rawlab_x3f_create();
        let status =
            crate::rawlab_x3f_decode(handle, mono_path.as_ptr(), 0, 1, ptr::null(), &mut output);
        assert_eq!(status, 0);
        assert_eq!(
            CStr::from_ptr(crate::rawlab_x3f_error(handle))
                .to_str()
                .unwrap(),
            "White balance \"Monochrome\" has no calibration in this file; rendered with \"Auto\""
        );
        let samples = output.width as usize * output.height as usize * 3;
        assert!(std::slice::from_raw_parts(output.pixels, samples) == auto.0);
        crate::rawlab_x3f_free(handle);
    }

    let uncalibrated_file = TempFile::new(&classic_dp1s_photo(SMALL, "Monochrome", false));
    let err = crate::decode(&uncalibrated_file.0, 0, 1, &AtomicBool::new(false))
        .expect_err("Classic X3F without any calibration tables must fail");
    assert!(
        err.contains("missing white-balance calibration"),
        "unexpected error: {err}"
    );
}

#[test]
fn camera_codes_follow_the_same_rules() {
    let lists: Lists<'_> = &[
        (
            "WhiteBalanceGains",
            &[("Auto", "GAIN"), ("Shade", "GAIN"), ("Fluorescent", "GAIN")],
        ),
        (
            "WhiteBalanceColorCorrections",
            &[("Auto", "CC"), ("Shade", "CC"), ("Fluorescent", "CC")],
        ),
    ];
    for (code, used, recorded) in [
        (1, "Auto", None),
        (3, "Shade", None),
        (6, "Fluorescent", None),
        (11, "Auto", Some("ColorTemp")),
        (99, "Auto", Some("code 99")),
    ] {
        let expected = recorded.map(|name| (name.to_owned(), used.to_owned()));
        assert_eq!(
            resolved_wb("SIGMA DP2 Merrill", "", lists, Some(code)),
            (used.to_owned(), Ok(expected)),
            "code {code}"
        );
    }
}

#[test]
fn a_list_with_tens_of_thousands_of_names_does_not_hold_the_decoder() {
    let names: Vec<_> = (0..80_000).map(|index| format!("N{index}")).collect();
    let list: Vec<_> = names
        .iter()
        .map(|name| (name.as_str(), "MISSING"))
        .collect();
    let started = std::time::Instant::now();
    let (_, result) = resolved_wb(
        "SIGMA DP2 Merrill",
        "ColorTemp",
        &[("WhiteBalanceGains", &list)],
        None,
    );
    assert!(result.is_err());
    // Searching the list once per name in it took 32 s; a fixed set of names takes milliseconds.
    assert!(started.elapsed().as_secs() < 5, "{:?}", started.elapsed());
}
