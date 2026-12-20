use crate::settings::SavedSettings;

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

pub fn merrill(s: &SavedSettings) -> Result<MerrillSettings, String> {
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
        let mut settings = SavedSettings {
            color_mode: "Neutral".into(),
            color_adjustment: [1.0; 3],
            ..Default::default()
        };
        assert_eq!(
            merrill(&settings).unwrap().color_mode,
            x3f_sys::ColorMode::Neutral
        );
        settings.color_mode = "Vivid".into();
        settings.contrast = 0.2;
        settings.saturation = 0.2;
        settings.unknown.push((31, 0.2));
        assert_eq!(
            merrill(&settings).unwrap().color_mode,
            x3f_sys::ColorMode::Vivid
        );

        // Nonzero sharpness, Fill Light, color wheel, and out-of-range finite sliders
        // must not reject decoding.
        settings.sharpness = 0.4;
        settings.fill_light = 0.25;
        settings.color_adjustment = [1.1, 1.0, 0.9];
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
}
