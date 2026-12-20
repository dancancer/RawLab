package com.rawlab.android.engine

import androidx.annotation.StringRes
import com.rawlab.android.R
import kotlin.math.abs

enum class AnalogNegativeScanPreset(
    val id: String,
    @StringRes val titleRes: Int,
    val settings: AnalogNegativeScanSettings,
) {
    NEUTRAL_DIRECT("neutral_direct", R.string.analog_scan_preset_neutral, AnalogNegativeScanSettings()),
    AUTO_WB_DIRECT("auto_wb_direct", R.string.analog_scan_preset_auto_wb, AnalogNegativeScanSettings(autoWb = "smaller_cast")),
    EXPOSURE_PLUS_07("exposure_plus_07", R.string.analog_scan_preset_exp_07, AnalogNegativeScanSettings(exposureEv = 0.7)),
    CONTRAST_125("contrast_125", R.string.analog_scan_preset_contrast_125, AnalogNegativeScanSettings(contrast = 1.25)),
    CYAN_050_AUTO_WB_OFF("cyan_050_auto_wb_off", R.string.analog_scan_preset_cyan_off, AnalogNegativeScanSettings(autoWb = "off", cyan = 0.50)),
    CYAN_050_AUTO_WB_ON("cyan_050_auto_wb_on", R.string.analog_scan_preset_cyan_on, AnalogNegativeScanSettings(autoWb = "smaller_cast", cyan = 0.50)),
    RED_670NM("red_670nm", R.string.analog_scan_preset_red_670, AnalogNegativeScanSettings(redNm = 670.0)),
    WIDEBAND_80NM("wideband_80nm", R.string.analog_scan_preset_bw_80, AnalogNegativeScanSettings(bandwidthNm = 80.0)),
    ;

    fun matches(value: AnalogNegativeScanSettings, tolerance: Double = DEFAULT_MATCH_TOLERANCE): Boolean =
        value.autoWb == settings.autoWb &&
            abs(value.redNm - settings.redNm) <= tolerance &&
            abs(value.greenNm - settings.greenNm) <= tolerance &&
            abs(value.blueNm - settings.blueNm) <= tolerance &&
            abs(value.bandwidthNm - settings.bandwidthNm) <= tolerance &&
            abs(value.exposureEv - settings.exposureEv) <= tolerance &&
            abs(value.contrast - settings.contrast) <= tolerance &&
            abs(value.cyan - settings.cyan) <= tolerance &&
            abs(value.magenta - settings.magenta) <= tolerance &&
            abs(value.yellow - settings.yellow) <= tolerance

    companion object {
        const val CUSTOM_ID = "custom"
        const val DEFAULT_MATCH_TOLERANCE = 1e-4

        fun byId(id: String): AnalogNegativeScanPreset? = entries.firstOrNull { it.id == id }

        fun matching(value: AnalogNegativeScanSettings, tolerance: Double = DEFAULT_MATCH_TOLERANCE): AnalogNegativeScanPreset? =
            entries.firstOrNull { it.matches(value, tolerance) }

        fun selectionId(value: AnalogNegativeScanSettings, tolerance: Double = DEFAULT_MATCH_TOLERANCE): String =
            matching(value, tolerance)?.id ?: CUSTOM_ID
    }
}
