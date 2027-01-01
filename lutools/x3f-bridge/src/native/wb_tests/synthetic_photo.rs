//! Builds small synthetic Merrill files. Uses only `std`: CMake also compiles this file alone.

/// Columns and rows.
pub type Size = [u32; 2];
/// Too small for SPP, which leaves the camera color mode renderer.
pub const SMALL: Size = [64, 48];

pub const NEUTRAL: [f32; 9] = [1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0];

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

pub fn camf_property_list(list_name: &str, entries: &[(&str, &str)]) -> Vec<u8> {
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

pub fn camf_matrix(name: &str, kind: u32, dims: &[u32], data: &[u8]) -> Vec<u8> {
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

pub fn camf_floats(name: &str, dims: &[u32], values: &[f32]) -> Vec<u8> {
    let data: Vec<u8> = values.iter().flat_map(|v| v.to_le_bytes()).collect();
    camf_matrix(name, 3, dims, &data)
}

pub fn camf_section(plain: &[u8]) -> Vec<u8> {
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

pub fn camera_section(model: &str) -> Vec<u8> {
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

pub fn x3f_file(
    [columns, rows]: Size,
    header_wb: &str,
    sections: &[(&[u8; 4], Vec<u8>)],
) -> Vec<u8> {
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
pub fn merrill_photo(size: Size, header_wb: &str, saved: &[(u8, f32)]) -> Vec<u8> {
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

/// 构造极小的 Classic DP1S 照片（v2.2 文件头、DP1_* 校准表），测试白平衡代用与缺表报错。
#[cfg(test)]
pub fn classic_dp1s_photo(size: Size, header_wb: &str, calibrated: bool) -> Vec<u8> {
    let [columns, rows] = size;
    let settings = [
        ("Auto", [1.3, 1.0, 1.5]),
        ("Sunlight", [1.2, 1.0, 1.7]),
        ("Shade", [1.6, 1.0, 1.1]),
        ("Overcast", [1.4, 1.0, 1.4]),
    ];
    let mut camf = Vec::new();
    if calibrated {
        for list in ["DP1_WhiteBalanceGains", "DP1_WhiteBalanceColorCorrections"] {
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
                &format!("DP1_WhiteBalanceGains_{name}"),
                &[3],
                &gain,
            ));
            let mut matrix = NEUTRAL;
            matrix[1] = gain[0] - 1.4;
            matrix[8] = gain[2] / 1.5;
            camf.extend(camf_floats(
                &format!("DP1_WhiteBalanceColorCorrections_{name}"),
                &[3, 3],
                &matrix,
            ));
        }
    }
    camf.extend(camf_floats("CaptureISO", &[1], &[100.0]));
    for (name, values) in [
        ("RawSaturationLevel", &[4095_i16, 4095, 4095][..]),
        ("DarkLevel", &[0_i16, 0, 0]),
    ] {
        let bytes: Vec<u8> = values.iter().flat_map(|v| v.to_le_bytes()).collect();
        camf.extend(camf_matrix(name, 0, &[values.len() as u32], &bytes));
    }
    for (name, values) in [
        ("KeepImageArea", &[0_u32, 0, columns - 1, rows - 1][..]),
        ("ActiveImageArea", &[4, 4, columns - 5, rows - 5]),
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
    let mut file = vec![0_u8; 424];
    file[..4].copy_from_slice(b"FOVb");
    file[4..8].copy_from_slice(&0x0002_0002_u32.to_le_bytes());
    file[28..32].copy_from_slice(&columns.to_le_bytes());
    file[32..36].copy_from_slice(&rows.to_le_bytes());
    file[40..40 + header_wb.len()].copy_from_slice(header_wb.as_bytes());
    let sections: [(&[u8; 4], Vec<u8>); 3] = [
        (b"PROP", camera_section("SIGMA DP1S")),
        (b"IMAG", raw_section(size)),
        (b"CAMF", camf_section(&camf)),
    ];
    let mut directory = b"SECd".to_vec();
    directory.extend(words(&[0x0002_0000, sections.len() as u32]));
    for (kind, section) in &sections {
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

// 仓库不收 X3F 文件。C++ 和 Mac 测试要用的照片在编译测试时由 CMake 用 rustc 单独编译本文件生成。
#[cfg(not(test))]
fn main() {
    let path = std::env::args_os().nth(1).expect("output path");
    // C++ 测试改写这些已有的调整项，所以先都写成 0。
    let unedited = [1, 5, 7, 8, 9].map(|kind| (kind, 0.0));
    std::fs::write(path, merrill_photo(SMALL, "Auto", &unedited)).unwrap();
}
