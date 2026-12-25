//! White balance names of small synthetic Merrill files, up to the finished pixels.

use super::*;
use std::{
    ffi::CStr,
    sync::atomic::{AtomicUsize, Ordering},
};

/// Columns and rows.
type Size = [u32; 2];
/// The smallest size that passes every stage of the SPP renderer.
const SPP: Size = [336, 656];
/// Too small for SPP, which leaves the camera color mode renderer.
const SMALL: Size = [64, 48];

const NEUTRAL: [f32; 9] = [1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0];

fn words(values: &[u32]) -> Vec<u8> {
    values.iter().flat_map(|v| v.to_le_bytes()).collect()
}

fn camf_entry(id: &[u8; 4], name: &str, value: impl FnOnce(u32) -> Vec<u8>) -> Vec<u8> {
    let value_offset = 20 + name.len() as u32 + 1;
    let value = value(value_offset);
    let mut out = id.to_vec();
    out.extend(words(&[
        0x10000,
        value_offset + value.len() as u32,
        20,
        value_offset,
    ]));
    out.extend_from_slice(name.as_bytes());
    out.push(0);
    out.extend(value);
    out
}

fn camf_property_list(list_name: &str, entries: &[(&str, &str)]) -> Vec<u8> {
    camf_entry(b"CMbP", list_name, |value_offset| {
        let count = entries.len() as u32;
        let mut value = words(&[count, value_offset + 8 + count * 8]);
        let mut pool = Vec::new();
        for (key, target) in entries {
            for text in [key, target] {
                value.extend_from_slice(&(pool.len() as u32).to_le_bytes());
                pool.extend_from_slice(text.as_bytes());
                pool.push(0);
            }
        }
        value.extend(pool);
        value
    })
}

fn camf_matrix(name: &str, kind: u32, dims: &[u32], data: &[u8]) -> Vec<u8> {
    camf_entry(b"CMbM", name, |value_offset| {
        let count = dims.len() as u32;
        let mut value = words(&[kind, count, value_offset + 12 + count * 12]);
        for (index, &size) in dims.iter().enumerate() {
            value.extend(words(&[size, 20, index as u32]));
        }
        value.extend_from_slice(data);
        value
    })
}

fn camf_floats(name: &str, dims: &[u32], values: &[f32]) -> Vec<u8> {
    let data: Vec<u8> = values.iter().flat_map(|v| v.to_le_bytes()).collect();
    camf_matrix(name, 3, dims, &data)
}

fn camf_section(plain: &[u8]) -> Vec<u8> {
    let crypt_key: u32 = 0x1234_5678;
    let mut key = crypt_key;
    let mut secc = b"SECc".to_vec();
    secc.extend(words(&[0x0002_0000, 2, 0, 0, 0, crypt_key]));
    for byte in plain {
        key = key.wrapping_mul(1597).wrapping_add(51749) % 244944;
        let tmp = ((key as i64) * 301_593_171_i64 >> 24) as u32;
        let a = (key << 8).wrapping_sub(tmp);
        let mix = ((a >> 1).wrapping_add(tmp)) >> 17;
        secc.push(byte ^ mix as u8);
    }
    secc
}

fn camera_section(model: &str) -> Vec<u8> {
    let properties = [
        ("CAMMANUF", "SIGMA"),
        ("CAMMODEL", model),
        ("RESOLUTION", "HI"),
    ];
    let mut offsets = Vec::new();
    let mut pool = Vec::new();
    for text in properties.iter().flat_map(|(key, value)| [key, value]) {
        offsets.push(pool.len() as u32);
        pool.extend(text.encode_utf16().chain([0]));
    }
    let mut secp = b"SECp".to_vec();
    secp.extend(words(&[
        0x0002_0000,
        properties.len() as u32,
        0,
        0,
        pool.len() as u32,
    ]));
    secp.extend(words(&offsets));
    secp.extend(pool.iter().flat_map(|unit| unit.to_le_bytes()));
    secp
}

fn x3f_file([columns, rows]: Size, header_wb: &str, sections: &[(&[u8; 4], Vec<u8>)]) -> Vec<u8> {
    let mut file = vec![0_u8; 424];
    file[..4].copy_from_slice(b"FOVb");
    file[4..8].copy_from_slice(&0x0003_0000_u32.to_le_bytes());
    file[28..32].copy_from_slice(&columns.to_le_bytes());
    file[32..36].copy_from_slice(&rows.to_le_bytes());
    file[40..40 + header_wb.len()].copy_from_slice(header_wb.as_bytes());
    file[72..77].copy_from_slice(b"Vivid");
    let mut directory = b"SECd".to_vec();
    directory.extend(words(&[0x0002_0000, sections.len() as u32]));
    for (kind, section) in sections {
        directory.extend(words(&[file.len() as u32, section.len() as u32]));
        directory.extend_from_slice(*kind);
        file.extend_from_slice(section);
        file.resize(file.len().next_multiple_of(4), 0);
    }
    let directory_offset = file.len() as u32;
    file.extend(directory);
    file.extend_from_slice(&directory_offset.to_le_bytes());
    file
}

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

/// JPEG with nothing but the EXIF colour space that the Merrill renderer asks for.
fn thumbnail_section([columns, rows]: Size) -> Vec<u8> {
    let mut tiff = b"II\x2a\0\x08\0\0\0".to_vec();
    for (tag, kind, value) in [(0x8769_u16, 4_u16, 26), (0xa001, 3, 1)] {
        tiff.extend([1, tag, kind].iter().flat_map(|v| v.to_le_bytes()));
        tiff.extend(words(&[1, value, 0]));
    }
    let mut jpeg = b"\xff\xd8\xff\xe1".to_vec();
    jpeg.extend_from_slice(&(tiff.len() as u16 + 8).to_be_bytes());
    jpeg.extend_from_slice(b"Exif\0\0");
    jpeg.extend(tiff);
    jpeg.extend_from_slice(b"\xff\xd9");
    let mut seci = b"SECi".to_vec();
    seci.extend(words(&[0x0002_0000, 2, 0x12, columns, rows, 0]));
    seci.extend(jpeg);
    seci
}

/// Four dark rows, then a ramp that ends in clipped highlights.
fn raw_section([columns, rows]: Size) -> Vec<u8> {
    let mut seci = b"SECi".to_vec();
    seci.extend(words(&[0x0002_0000, 3, 6, columns, rows, columns * 4]));
    seci.extend((0..1024_i16).flat_map(|i| ((i - 512) * 8).to_le_bytes()));
    for row in 0..rows {
        let mut last = [0_i32; 3];
        for column in 0..columns {
            let shielded = row < 4 || !(2..columns - 2).contains(&column);
            let ramp = if shielded {
                0
            } else {
                (row * 500 / rows + column * 500 / columns) as i32
            };
            let mut packed = 0;
            for (channel, last) in last.iter_mut().enumerate() {
                let level = 8 + (ramp * (4 - channel as i32) / 4).min(500);
                packed |= ((level - *last + 512) as u32) << (channel * 10);
                *last = level;
            }
            seci.extend_from_slice(&packed.to_le_bytes());
        }
    }
    seci
}

/// Each setting has its own gain and matrix, so a wrong choice changes pixels.
fn merrill_photo(size: Size, header_wb: &str, saved: &[(u8, f32)]) -> Vec<u8> {
    let [columns, rows] = size;
    let settings = [
        ("Auto", [1.3, 1.0, 1.5]),
        ("Sunlight", [1.2, 1.0, 1.7]),
        ("Shade", [1.6, 1.0, 1.1]),
        ("Overcast", [1.4, 1.0, 1.4]),
        ("Fluorescent", [1.1, 1.0, 2.1]),
    ];
    let mut camf = Vec::new();
    for list in ["WhiteBalanceGains", "WhiteBalanceColorCorrections"] {
        let targets = settings.map(|(name, _)| (name, format!("{list}_{name}")));
        camf.extend(camf_property_list(
            list,
            &targets
                .each_ref()
                .map(|(name, target)| (*name, target.as_str())),
        ));
    }
    for (name, gain) in settings {
        camf.extend(camf_floats(
            &format!("WhiteBalanceGains_{name}"),
            &[3],
            &gain,
        ));
        let mut matrix = NEUTRAL;
        matrix[1] = gain[0] - 1.4;
        matrix[8] = gain[2] / 1.5;
        camf.extend(camf_floats(
            &format!("WhiteBalanceColorCorrections_{name}"),
            &[3, 3],
            &matrix,
        ));
    }
    camf.extend(camf_property_list(
        "ColorModeCompensations",
        &[("Vivid", "VividMatrix")],
    ));
    camf.extend(camf_floats(
        "VividMatrix",
        &[3, 3],
        &[1.4, -0.2, -0.2, -0.2, 1.4, -0.2, -0.2, -0.2, 1.4],
    ));
    for (name, value) in [("CaptureISO", 100.0), ("SensorISO", 100.0)] {
        camf.extend(camf_floats(name, &[1], &[value]));
    }
    camf.extend(camf_floats("ColorDQCamRGB", &[3], &[4.0; 3]));
    for (name, values) in [
        ("ISOrange", &[1][..]),
        ("ImageDepth", &[12]),
        ("SkipStepFlags", &[1 << 4 | 1 << 9]),
        ("KeepImageArea", &[0, 0, columns - 1, rows - 1]),
        ("ActiveImageArea", &[8, 8, columns - 9, rows - 9]),
        ("DarkShieldTop", &[0, 0, columns - 1, 3]),
    ] {
        camf.extend(camf_matrix(name, 1, &[values.len() as u32], &words(values)));
    }
    camf.extend(camf_matrix(
        "DarkShieldColRange",
        1,
        &[2, 2],
        &words(&[0, 1, columns - 2, columns - 1]),
    ));
    camf.extend(camf_matrix(
        "BadPixelsF20",
        1,
        &[3, 1],
        &words(&[10, 10, 0]),
    ));
    let mut file = x3f_file(
        size,
        header_wb,
        &[
            (b"PROP", camera_section("SIGMA DP2 Merrill")),
            (b"IMA2", thumbnail_section(size)),
            (b"IMAG", raw_section(size)),
            (b"CAMF", camf_section(&camf)),
        ],
    );
    for (index, (kind, value)) in saved.iter().enumerate() {
        file[104 + index] = *kind;
        file[168 + index * 4..][..4].copy_from_slice(&value.to_le_bytes());
    }
    file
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
        // Classic keeps refusing: no replacement is defined for it.
        (
            "SIGMA DP2",
            "Monochrome",
            &[
                ("WhiteBalanceGains", &[("Auto", "GAIN")]),
                ("WhiteBalanceColorCorrections", &[("Auto", "CC")]),
            ],
        ),
    ] {
        assert_eq!(
            resolved_wb(model, header_wb, lists, None),
            (header_wb.to_owned(), missing())
        );
    }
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

/// `x3f_render_tests` changes the header of this file to cover the C++ side.
#[test]
fn committed_fixture_is_the_small_photo_of_this_builder() {
    let unedited = [1, 5, 7, 8, 9].map(|kind| (kind, 0.0));
    let fixture = include_bytes!("../../../tests/fixtures/synthetic-merrill.x3f");
    assert!(fixture[..] == merrill_photo(SMALL, "Auto", &unedited)[..]);
}
