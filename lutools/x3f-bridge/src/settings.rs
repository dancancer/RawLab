#[derive(Debug, Default, serde::Deserialize)]
pub struct SavedSettings {
    pub width: u32,
    pub height: u32,
    pub rotation: u32,
    pub white_balance: String,
    #[serde(default)]
    pub color_mode: String,
    pub exposure: f64,
    pub contrast: f64,
    pub shadow: f64,
    pub highlight: f64,
    pub saturation: f64,
    pub sharpness: f64,
    pub fill_light: f64,
    pub color_adjustment: [f64; 3],
    #[serde(default, alias = "unknown_adjustments")]
    pub unknown: Vec<(u8, f64)>,
}

pub fn parse(data: &[u8]) -> Result<SavedSettings, String> {
    parse_settings(data, true)
}

pub fn parse_merrill(data: &[u8]) -> Result<SavedSettings, String> {
    parse_settings(data, true)
}

fn parse_settings(data: &[u8], skip_unknown: bool) -> Result<SavedSettings, String> {
    if data.len() < 40 || &data[..4] != b"FOVb" {
        return Err("Truncated or invalid X3F header".into());
    }
    let word = |offset| u32::from_le_bytes(data[offset..offset + 4].try_into().unwrap());
    let (types, count) = match word(4) {
        0x20001 | 0x20002 => (72, 32),
        0x20003 => (104, 32),
        0x30000 => (104, 64),
        _ => {
            // Older/extended X3F headers without the standard saved-settings block
            // retain basic dimensions and rotation with neutral saved adjustments.
            let rotation = match word(36) {
                r @ (0 | 90 | 180 | 270) => r,
                _ => 0,
            };
            return Ok(SavedSettings {
                width: word(28),
                height: word(32),
                rotation,
                color_adjustment: [1.0; 3],
                ..Default::default()
            });
        }
    };
    if data.len() < types + count * 5 {
        return Err("Truncated X3F saved settings".into());
    }
    let mut s = SavedSettings {
        width: word(28),
        height: word(32),
        rotation: word(36),
        ..Default::default()
    };
    if s.width == 0 || s.height == 0 || u64::from(s.width) * u64::from(s.height) > crate::MAX_SOURCE_PIXELS {
        return Err("Invalid X3F image dimensions".into());
    }
    if !matches!(s.rotation, 0 | 90 | 180 | 270) {
        return Err("Invalid saved X3F rotation".into());
    }
    let wb = data[40..72].split(|v| *v == 0).next().unwrap();
    if wb.len() == 32 || !wb.is_ascii() {
        return Err("Invalid saved X3F white balance".into());
    }
    s.white_balance = String::from_utf8(wb.to_vec()).unwrap();
    if types == 104 {
        let mode = data[72..104].split(|v| *v == 0).next().unwrap();
        if mode.len() == 32 || !mode.is_ascii() {
            return Err("Invalid saved X3F color mode".into());
        }
        s.color_mode = String::from_utf8(mode.to_vec()).unwrap();
    }
    let mut seen = [false; 256];
    for (i, kind) in data[types..types + count].iter().copied().enumerate() {
        // The format does not define a payload type for private extensions.
        // Merrill skips the entire slot before checking duplicates or reading a float.
        if kind == 0 || (skip_unknown && kind > 10) {
            continue;
        }
        if seen[kind as usize] {
            return Err("Duplicate saved X3F adjustment".into());
        }
        seen[kind as usize] = true;
        let value = f32::from_bits(word(types + count + i * 4)) as f64;
        if !value.is_finite() {
            return Err("Nonfinite saved X3F adjustment".into());
        }
        match kind {
            1 => s.exposure = value,
            2 => s.contrast = value,
            3 => s.shadow = value,
            4 => s.highlight = value,
            5 => s.saturation = value,
            6 => s.sharpness = value,
            7..=9 => s.color_adjustment[(kind - 7) as usize] = value,
            10 => s.fill_light = value,
            _ if value != 0.0 => s.unknown.push((kind, value)),
            _ => {}
        }
    }
    // 未编辑的文件使用三个零槽位表示没有颜色轮调整。
    if s.color_adjustment == [0.0; 3] {
        s.color_adjustment = [1.0; 3];
    }
    if s.color_adjustment.iter().any(|v| *v <= 0.0) {
        return Err("Invalid saved X3F color adjustment".into());
    }
    Ok(s)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn header() -> Vec<u8> {
        let mut bytes = vec![0; 232];
        bytes[..4].copy_from_slice(b"FOVb");
        bytes[4..8].copy_from_slice(&0x20002_u32.to_le_bytes());
        bytes[28..32].copy_from_slice(&2640_u32.to_le_bytes());
        bytes[32..36].copy_from_slice(&1760_u32.to_le_bytes());
        bytes[36..40].copy_from_slice(&90_u32.to_le_bytes());
        bytes[40..48].copy_from_slice(b"Sunlight");
        bytes
    }

    fn merrill_header() -> Vec<u8> {
        let mut bytes = header();
        bytes.resize(424, 0);
        bytes[4..8].copy_from_slice(&0x30000_u32.to_le_bytes());
        bytes[72..79].copy_from_slice(b"Neutral");
        bytes
    }

    #[test]
    fn classic_header_uses_saved_values_and_zero_color_is_identity() {
        let mut data = header();
        data[72] = 1;
        data[104..108].copy_from_slice(&(-0.5_f32).to_le_bytes());
        let s = parse(&data).expect("valid Classic saved settings");
        assert_eq!((s.width, s.height, s.rotation), (2640, 1760, 90));
        assert_eq!(s.white_balance, "Sunlight");
        assert_eq!(s.exposure, -0.5);
        assert_eq!(s.color_adjustment, [1.0; 3]);
    }

    #[test]
    fn malformed_headers_and_nonfinite_values_are_rejected() {
        let mut data = header();
        assert!(parse(&data[..231]).is_err());
        data[72] = 1;
        data[104..108].copy_from_slice(&f32::NAN.to_le_bytes());
        assert!(parse(&data).is_err());
        data = header();
        data[36..40].copy_from_slice(&12_u32.to_le_bytes());
        assert!(parse(&data).is_err());
    }

    #[test]
    fn merrill_layout_uses_sixty_four_slots_after_color_mode() {
        let mut bytes = merrill_header();
        bytes[104] = 1;
        bytes[105] = 12;
        bytes[168..172].copy_from_slice(&0.5_f32.to_le_bytes());
        bytes[172..176].copy_from_slice(&0.5_f32.to_le_bytes());
        let s = parse_merrill(&bytes).unwrap();
        assert_eq!(s.color_mode, "Neutral");
        assert_eq!(s.exposure, 0.5);
        assert!(s.unknown.is_empty());
        assert!(parse_merrill(&bytes[..423]).is_err());
    }

    #[test]
    fn merrill_ignores_private_payloads_but_validates_known_adjustments() {
        let mut bytes = merrill_header();
        bytes[104..107].copy_from_slice(&[31, 31, 2]);
        bytes[168..172].copy_from_slice(&0x7f800000_u32.to_le_bytes());
        bytes[172..176].copy_from_slice(&0x7fc00000_u32.to_le_bytes());
        bytes[176..180].copy_from_slice(&0.25_f32.to_le_bytes());
        let s = parse_merrill(&bytes).unwrap();
        assert_eq!(s.contrast, 0.25);
        assert!(s.unknown.is_empty());

        bytes[105] = 2;
        assert!(parse_merrill(&bytes).unwrap_err().contains("Nonfinite"));
        bytes[172..176].copy_from_slice(&0.0_f32.to_le_bytes());
        assert!(parse_merrill(&bytes).unwrap_err().contains("Duplicate"));
    }

    #[test]
    fn unknown_nonzero_controls_are_skipped_per_spec() {
        let mut data = header();
        data[72] = 31;
        data[104..108].copy_from_slice(&0.75_f32.to_le_bytes());
        assert!(parse(&data).unwrap().unknown.is_empty());
        data[72] = 1;
        data[104..108].copy_from_slice(&0x7f800000_u32.to_le_bytes());
        assert!(parse(&data).unwrap_err().contains("Nonfinite"));
    }

    #[test]
    fn legacy_v20_classic_header_falls_back_to_neutral_settings() {
        let mut data = header();
        data[4..8].copy_from_slice(&0x20000_u32.to_le_bytes());
        let s = parse(&data[..40]).expect("v2.0 Classic header should use neutral settings");
        assert_eq!((s.width, s.height, s.rotation), (2640, 1760, 90));
        assert_eq!(s.color_adjustment, [1.0; 3]);
        assert_eq!(s.exposure, 0.0);
    }

    #[test]
    fn duplicate_controls_cannot_hide_an_unsupported_saved_value() {
        let mut data = header();
        data[72] = 2;
        data[73] = 2;
        data[104..108].copy_from_slice(&2_f32.to_le_bytes());
        assert!(parse(&data).unwrap_err().contains("Duplicate"));
    }
}
