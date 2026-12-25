use crate::settings::MerrillSavedSettings;

pub struct MerrillSettings {
    pub color_mode: x3f_sys::ColorMode,
    pub adjustments: x3f_sys::MerrillAdjustments,
}

fn clamp_merrill_slider(v: f64) -> f64 {
    if v.is_finite() {
        v.clamp(-2.0, 2.0)
    } else {
        v
    }
}

pub fn merrill(s: &MerrillSavedSettings) -> Result<MerrillSettings, String> {
    use x3f_sys::ColorMode;
    let color_mode = match s.color_mode.parse() {
        Ok(
            mode @ (ColorMode::Standard
            | ColorMode::Vivid
            | ColorMode::Neutral
            | ColorMode::Portrait
            | ColorMode::Landscape
            | ColorMode::FCBlue),
        ) => mode,
        _ => ColorMode::AsShot,
    };
    // Saved sharpness, Fill Light, color wheel, and unknown header extensions do
    // not block Merrill decoding; finite tone/saturation sliders clamp to [-2, 2].
    Ok(MerrillSettings {
        color_mode,
        adjustments: x3f_sys::MerrillAdjustments::new(
            clamp_merrill_slider(s.exposure),
            clamp_merrill_slider(s.contrast),
            clamp_merrill_slider(s.shadow),
            clamp_merrill_slider(s.highlight),
            clamp_merrill_slider(s.saturation),
        )
        .map_err(|error| error.to_string())?,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn merrill_accepts_camera_modes_fallbacks_and_clamped_adjustments() {
        let mut settings = MerrillSavedSettings {
            color_mode: "Neutral".into(),
            ..Default::default()
        };
        assert_eq!(
            merrill(&settings).unwrap().color_mode,
            x3f_sys::ColorMode::Neutral
        );
        settings.color_mode = "Vivid".into();
        settings.contrast = 0.2;
        settings.saturation = 0.2;
        assert_eq!(
            merrill(&settings).unwrap().color_mode,
            x3f_sys::ColorMode::Vivid
        );

        settings.exposure = 3.0;
        settings.highlight = -2.5;
        assert_eq!(
            merrill(&settings).unwrap().color_mode,
            x3f_sys::ColorMode::Vivid
        );

        // Unknown or empty color modes fall back to AsShot.
        settings.color_mode = "Cinema".into();
        assert_eq!(
            merrill(&settings).unwrap().color_mode,
            x3f_sys::ColorMode::AsShot
        );
        settings.color_mode.clear();
        assert_eq!(
            merrill(&settings).unwrap().color_mode,
            x3f_sys::ColorMode::AsShot
        );

        // Corrupt non-finite values are still rejected.
        settings.exposure = f64::NAN;
        assert!(merrill(&settings).is_err());
    }

    #[test]
    fn merrill_parses_raw_header_with_spp_color_wheel_and_private_slots() {
        const SLOT_TYPES_OFFSET: usize = 104;
        const SLOT_VALUES_OFFSET: usize = 168;
        const KIND_SHARPNESS: u8 = 6;
        const KIND_COLOR_R: u8 = 7;
        const KIND_COLOR_G: u8 = 8;
        const KIND_COLOR_B: u8 = 9;
        const KIND_FILL_LIGHT: u8 = 10;
        const KIND_PRIVATE_EXT: u8 = 31;

        let mut raw = vec![0_u8; 424];
        raw[..4].copy_from_slice(b"FOVb");
        raw[4..8].copy_from_slice(&0x30000_u32.to_le_bytes());
        raw[28..32].copy_from_slice(&4704_u32.to_le_bytes());
        raw[32..36].copy_from_slice(&3136_u32.to_le_bytes());
        raw[40..44].copy_from_slice(b"Auto");
        raw[72..79].copy_from_slice(b"Neutral");

        let slots: [(u8, f32); 6] = [
            (KIND_SHARPNESS, 0.4),
            (KIND_COLOR_R, -0.05),
            (KIND_COLOR_G, 0.02),
            (KIND_COLOR_B, 0.0),
            (KIND_FILL_LIGHT, 0.25),
            (KIND_PRIVATE_EXT, 0.2),
        ];
        for (idx, (kind, value)) in slots.iter().enumerate() {
            raw[SLOT_TYPES_OFFSET + idx] = *kind;
            let off = SLOT_VALUES_OFFSET + idx * 4;
            raw[off..off + 4].copy_from_slice(&value.to_le_bytes());
        }

        let parsed = crate::settings::parse_merrill(&raw).expect("raw Merrill header parses");
        assert_eq!(
            merrill(&parsed).unwrap().color_mode,
            x3f_sys::ColorMode::Neutral
        );
    }
}
