package com.rawlab.android.engine

import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.BwMixerSettings
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.ColorGradingSettings
import com.rawlab.android.settings.ColorGradingWheel
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.GrainFormatPreset
import com.rawlab.android.settings.GrainToneCurve
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.LocalMaskConstants
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.MaskComponentKind
import com.rawlab.android.settings.PointColorSettings
import com.rawlab.android.settings.SelectiveColorMethod
import com.rawlab.android.settings.SelectiveColorSettings
import com.rawlab.android.settings.SpotHealShape
import com.rawlab.android.settings.SpotHealSourceMode
import com.rawlab.android.settings.SpotHealSettings
import com.rawlab.android.settings.ToneCurveParametric
import com.rawlab.android.settings.ToneCurveShape
import com.rawlab.android.settings.canonicalZero
import com.rawlab.android.settings.hasRaster
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.ConcurrentHashMap

internal enum class TlvOp(val code: Int) { FULL_SNAPSHOT(0), INCREMENTAL_PATCH(1) }

internal enum class TlvMode(val code: Int) { SDR(0), HDR(1) }

internal enum class TlvValueType(val code: Int) { BOOL(0), U32(1), I32(2), F32(3), F64(4), UTF8(5), BLOB(6) }

internal object TlvTag {
    const val SCHEMA_VERSION = 0x0001
    const val PROCESSING_VERSION = 0x0002
    const val X3F_MODE = 0x0003
    const val INPUT_PATH = 0x0004
    const val RASTER_INPUT = 0x0005
    const val OUTPUT_PATH = 0x0006
    const val OUTPUT_FORMAT = 0x0007
    const val JPEG_QUALITY = 0x0008
    const val OUTPUT_LONG_EDGE = 0x0009
    const val OUTPUT_SHARPENING = 0x000A
    const val RAW_DETAIL = 0x000B
    const val TIFF_COMPRESSION = 0x000C
    const val EXPORT_COLOR_SPACE = 0x000D
    const val INPUT_PROFILE_SOURCE = 0x000E
    const val INPUT_PROFILE_PATH = 0x000F
    const val INPUT_PROFILE_SHA256 = 0x0010
    const val INPUT_PROFILE_NAME = 0x0011
    const val INPUT_PROFILE_CAMERA_MODEL = 0x0012
    const val INPUT_PROFILE_DNG_INDEX = 0x0013
    const val INPUT_PROFILE_FLAGS = 0x0014
    const val CAPTURE_SHARPENING_FLAGS = 0x0015
    const val CAPTURE_SHARPENING_RADIUS = 0x0016
    const val CAPTURE_SHARPENING_THRESHOLD = 0x0017
    const val CAPTURE_SHARPENING_ITERATIONS = 0x0018
    const val CAPTURE_SHARPENING_CORNER_BOOST = 0x0019
    const val LOOK_PATH = 0x0100
    const val LOOK_STRENGTH = 0x0101
    const val MASTER_RECIPE_ACTIVE = 0x0102
    const val MASTER_RECIPE_STRENGTH = 0x0103
    const val MASTER_RECIPE_CUSTOM_WB = 0x0104
    const val MASTER_RECIPE_TEMP_KELVIN = 0x0105
    const val MASTER_RECIPE_TINT = 0x0106
    const val MASTER_RECIPE_WB_POLICY = 0x0107
    const val MASTER_RECIPE_STACKS_BASE = 0x0108
    const val MASTER_RECIPE_EXPOSURE_DELTA_EV = 0x0109
    const val MASTER_RECIPE_HIGHLIGHTS_DELTA = 0x010A
    const val MASTER_RECIPE_SHADOWS_DELTA = 0x010B
    const val MASTER_RECIPE_TINT_DELTA = 0x010C
    const val EXPOSURE_EV = 0x0200
    const val EXPOSURE_MODE = 0x0201
    const val BRIGHTNESS = 0x0202
    const val CONTRAST = 0x0203
    const val HIGHLIGHTS = 0x0204
    const val SHADOWS = 0x0205
    const val S_CURVE = 0x0206
    const val TONE_CURVE_MASTER = 0x0207
    const val TONE_CURVE_RED = 0x0208
    const val TONE_CURVE_GREEN = 0x0209
    const val TONE_CURVE_BLUE = 0x020A
    const val CURVE_APPLY_TO_LUMINOSITY = 0x020B
    const val PARAMETRIC_CURVE = 0x020C
    const val TONE_BLACK_POINT = 0x020D
    const val TONE_WHITE_POINT = 0x020E
    const val COLOR_VIBRANCE = 0x020F
    const val WB_MODE = 0x0300
    const val WB_TEMP_KELVIN = 0x0301
    const val WB_TINT = 0x0302
    const val SATURATION = 0x0303
    const val GRADING_SHADOWS = 0x0304
    const val GRADING_MIDTONES = 0x0305
    const val GRADING_HIGHLIGHTS = 0x0306
    const val GRADING_GLOBAL = 0x0307
    const val GRADING_BLENDING = 0x0308
    const val GRADING_BALANCE = 0x0309
    const val HSL_HUE_RED = 0x0310
    const val HSL_SAT_RED = 0x0318
    const val HSL_LUM_RED = 0x0320
    const val HSL_ALL = 0x0328
    const val CAL_SHADOW_TINT = 0x0330
    const val CAL_RED_HUE = 0x0331
    const val CAL_RED_SAT = 0x0332
    const val CAL_GREEN_HUE = 0x0333
    const val CAL_GREEN_SAT = 0x0334
    const val CAL_BLUE_HUE = 0x0335
    const val CAL_BLUE_SAT = 0x0336
    const val POINT_COLOR = 0x0338
    const val SELECTIVE_COLOR = 0x0339
    const val BW_ENABLED = 0x033A
    const val BW_MIXER = 0x033B
    const val VIGNETTE_AMOUNT = 0x0400
    const val VIGNETTE_MIDPOINT = 0x0401
    const val VIGNETTE_ROUNDNESS = 0x0402
    const val VIGNETTE_FEATHER = 0x0403
    const val VIGNETTE_HIGHLIGHTS = 0x0404
    const val GRAIN_AMOUNT = 0x0405
    const val GRAIN_SIZE = 0x0406
    const val GRAIN_ROUGHNESS = 0x0407
    const val GRAIN_TONE_CURVE = 0x0408
    const val GRAIN_FORMAT_PRESET = 0x0409
    const val ATMOSPHERE_CLARITY = 0x040A
    const val ATMOSPHERE_DEHAZE = 0x040B
    const val ATMOSPHERE_TEXTURE = 0x040C
    const val HALATION_AMOUNT = 0x0410
    const val HALATION_THRESHOLD = 0x0411
    const val HALATION_RADIUS = 0x0412
    const val HALATION_HUE = 0x0413
    const val BLOOM_AMOUNT = 0x0414
    const val BLOOM_THRESHOLD = 0x0415
    const val BLOOM_RADIUS = 0x0416
    const val SHARPENING = 0x0500
    const val SHARPEN_V2_LUMINANCE = 0x0501
    const val SHARPEN_V2_RADIUS = 0x0502
    const val SHARPEN_V2_DETAIL = 0x0503
    const val SHARPEN_V2_MASKING = 0x0504
    const val RAW_NOISE_REDUCTION = 0x0505
    const val CHROMA_DENOISE = 0x0506
    const val WAVELET_DENOISE = 0x0507
    const val AI_DENOISE_BLEND = 0x0508

    const val CROP_X = 0x0600
    const val CROP_Y = 0x0601
    const val CROP_WIDTH = 0x0602
    const val CROP_HEIGHT = 0x0603
    const val QUARTER_TURNS = 0x0604
    const val FLIP_HORIZONTAL = 0x0605
    const val FLIP_VERTICAL = 0x0606
    const val STRAIGHTEN_DEGREES = 0x0607
    const val PERSPECTIVE_HORIZONTAL = 0x0608
    const val PERSPECTIVE_VERTICAL = 0x0609

    const val LENS_DISTORTION = 0x0610
    const val LENS_TCA = 0x0611
    const val LENS_VIGNETTING = 0x0612
    const val LENS_AUTO_CROP = 0x0613
    const val LENS_PROFILE_ID = 0x0614
    const val DEFRINGE_PURPLE_AMOUNT = 0x0615
    const val DEFRINGE_PURPLE_HUE = 0x0616
    const val DEFRINGE_GREEN_AMOUNT = 0x0617
    const val DEFRINGE_GREEN_HUE = 0x0618

    const val HDR_PROCESSING_VERSION = 0x0700
    const val HDR_INPUT_TYPE = 0x0701
    const val HDR_RELATIVE_TEMP = 0x0702
    const val HDR_RELATIVE_TINT = 0x0703
    const val HDR_PEAK_LIMIT_EV = 0x0704
    const val HDR_SDR_EXPOSURE_EV = 0x0705
    const val HDR_SDR_CONTRAST = 0x0706
    const val HDR_SDR_SATURATION = 0x0707
    const val HDR_SHARPENING = 0x0708
    const val HDR_CLARITY = 0x0709
    const val HDR_DEHAZE = 0x070A
    const val HDR_DENOISE = 0x070B
    const val HDR_LOOK_SHA256 = 0x070C
    const val HDR_OUTPUT_ENABLED = 0x070D
    const val HDR_BASE_COLOR = 0x070E

    const val HDR_CAMDEV_PRESENT = 0x0800
    const val HDR_CAMDEV_WB_MODE = 0x0801
    const val HDR_CAMDEV_TEMPERATURE = 0x0802
    const val HDR_CAMDEV_TINT = 0x0803
    const val HDR_CAMDEV_EXPOSURE_REF = 0x0804
    const val HDR_CAMDEV_FBDD_LEVEL = 0x0805
    const val HDR_CAMDEV_LENS_DISTORTION = 0x0806
    const val HDR_CAMDEV_LENS_TCA = 0x0807
    const val HDR_CAMDEV_LENS_VIGNETTING = 0x0808
    const val HDR_CAMDEV_LENS_AUTO_CROP = 0x0809
    const val HDR_CAMDEV_LENS_PROFILE_ID = 0x080A
    const val HDR_CAMDEV_CAMERA_PROFILE_PATH = 0x080B
    const val HDR_CAMDEV_CAMERA_PROFILE_SHA256 = 0x080C
    const val HDR_CAMDEV_USE_AI = 0x080D
    const val HDR_CAMDEV_PROCESSING_VERSION = 0x080E
    const val HDR_CAMDEV_RAW_DETAIL = 0x080F
    const val HDR_CAMDEV_CAPTURE_SHARPENING_FLAGS = 0x0810
    const val HDR_CAMDEV_CAPTURE_SHARPENING_RADIUS = 0x0811
    const val HDR_CAMDEV_CAPTURE_SHARPENING_THRESHOLD = 0x0812
    const val HDR_CAMDEV_CAPTURE_SHARPENING_ITERATIONS = 0x0813
    const val HDR_CAMDEV_CAPTURE_SHARPENING_CORNER_BOOST = 0x0814
    const val LOCAL_MASKS = 0x0A00
    const val SPOT_HEAL = 0x0A01

    fun isSdrOnlyTag(tag: Int): Boolean =
        tag == PROCESSING_VERSION ||
            tag == RAW_DETAIL ||
            tag == TIFF_COMPRESSION ||
            tag == EXPORT_COLOR_SPACE ||
            tag in 0x000E..0x0019 ||
            tag == X3F_MODE ||
            tag == RASTER_INPUT ||
            tag in 0x0102..0x0107 ||
            tag == EXPOSURE_MODE ||
            tag == BRIGHTNESS ||
            tag in 0x0300..0x0302 ||
            tag in 0x0330..0x033B ||
            tag in 0x0408..0x0416 ||
            tag in 0x0500..0x0508 ||
            tag in 0x0610..0x0618 ||
            tag in 0x0A00..0x0A1F

    fun isHdrOnlyTag(tag: Int): Boolean = tag in 0x0700..0x08FF
}

internal class TlvRecord(
    val tag: Int,
    val valueType: TlvValueType,
    val isNull: Boolean,
    val payload: ByteArray,
) {
    fun sameValue(other: TlvRecord?): Boolean =
        other != null &&
            tag == other.tag &&
            valueType == other.valueType &&
            isNull == other.isNull &&
            payload.contentEquals(other.payload)
}

internal class TlvFrameBuilder(
    private val op: TlvOp,
    private val mode: TlvMode,
) {
    private val seenTags = HashSet<Int>()
    private var sawHslIndividual = false
    private var sawHslAll = false
    private var sawCamDevFalse = false
    private var sawCamDevField = false
    private var recordCount = 0
    private val payload = ByteArrayOutputStream()

    val count: Int get() = recordCount

    fun addRecord(record: TlvRecord) {
        addRawRecord(record.tag, record.valueType, record.isNull, record.payload)
    }

    fun addBool(tag: Int, value: Boolean) {
        addRawRecord(tag, TlvValueType.BOOL, false, byteArrayOf(if (value) 1 else 0))
    }

    fun addU32(tag: Int, value: Long) {
        val buf = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(value.toInt()).array()
        addRawRecord(tag, TlvValueType.U32, false, buf)
    }

    fun addI32(tag: Int, value: Int) {
        val buf = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(value).array()
        addRawRecord(tag, TlvValueType.I32, false, buf)
    }

    fun addF32(tag: Int, value: Float) {
        require(value.isFinite()) { "Non-finite F32 for tag 0x${tag.toString(16)}" }
        val normalized = value.canonicalZero()
        val buf = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putFloat(normalized).array()
        addRawRecord(tag, TlvValueType.F32, false, buf)
    }

    fun addUtf8(tag: Int, value: String) {
        require('\u0000' !in value) { "NUL byte disallowed in UTF8 tag 0x${tag.toString(16)}" }
        val bytes = value.toByteArray(Charsets.UTF_8)
        require(bytes.size <= ParamsBinaryTlv.MAX_STRING_BYTES) {
            "UTF8 payload exceeds ${ParamsBinaryTlv.MAX_STRING_BYTES} bytes for tag 0x${tag.toString(16)}"
        }
        addRawRecord(tag, TlvValueType.UTF8, false, bytes)
    }

    fun addNull(tag: Int, valueType: TlvValueType) {
        addRawRecord(tag, valueType, true, ByteArray(0))
    }

    fun addBlob(tag: Int, data: ByteArray) {
        addRawRecord(tag, TlvValueType.BLOB, false, data)
    }

    fun addRawRecord(tag: Int, valueType: TlvValueType, isNull: Boolean, data: ByteArray) {
        require(tag in 0..0x08FF || tag in 0x0A00..0x0A1F) { "Unknown RFB1 tag 0x${tag.toString(16)}" }
        require(seenTags.add(tag)) { "Duplicate RFB1 tag 0x${tag.toString(16)}" }
        if (mode == TlvMode.SDR) {
            require(!TlvTag.isHdrOnlyTag(tag)) { "HDR-only tag 0x${tag.toString(16)} rejected in SDR frame" }
        } else {
            require(!TlvTag.isSdrOnlyTag(tag)) { "SDR-only tag 0x${tag.toString(16)} rejected in HDR frame" }
        }
        if (tag in TlvTag.HSL_HUE_RED..0x0327) {
            require(!sawHslAll) { "Cannot mix TAG_HSL_ALL with individual HSL tags" }
            sawHslIndividual = true
        } else if (tag == TlvTag.HSL_ALL) {
            require(!sawHslIndividual) { "Cannot mix TAG_HSL_ALL with individual HSL tags" }
            sawHslAll = true
        }
        if (tag == TlvTag.HDR_CAMDEV_PRESENT) {
            require(!isNull && data.size == 1 && data[0].toInt() in 0..1) { "Invalid TAG_HDR_CAMDEV_PRESENT" }
            val present = data[0].toInt() != 0
            if (!present) {
                require(!sawCamDevField) { "TAG_HDR_CAMDEV_PRESENT=false conflicts with camera_development tags" }
                sawCamDevFalse = true
            }
        } else if (tag in 0x0801..0x0814) {
            require(!sawCamDevFalse) { "camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false" }
            sawCamDevField = true
        }

        require(!isNull || data.isEmpty()) { "IS_NULL RFB1 record must have empty payload" }
        val hdr = ByteBuffer.allocate(ParamsBinaryTlv.RECORD_HEADER_BYTES).order(ByteOrder.LITTLE_ENDIAN)
            .putShort(tag.toShort())
            .put(valueType.code.toByte())
            .put((if (isNull) ParamsBinaryTlv.FLAG_IS_NULL else 0).toByte())
            .putInt(data.size)
            .array()
        payload.write(hdr)
        if (data.isNotEmpty()) {
            payload.write(data)
        }
        recordCount += 1
    }

    fun build(): ByteArray {
        val body = payload.toByteArray()
        val totalSize = ParamsBinaryTlv.FRAME_HEADER_BYTES + body.size
        require(totalSize <= ParamsBinaryTlv.MAX_FRAME_BYTES) {
            "RFB1 frame exceeds ${ParamsBinaryTlv.MAX_FRAME_BYTES} bytes ($totalSize)"
        }
        val modeFlags = op.code or (if (mode == TlvMode.HDR) ParamsBinaryTlv.MODE_KIND_HDR else 0)
        val out = ByteBuffer.allocate(totalSize).order(ByteOrder.LITTLE_ENDIAN)
        out.put(ParamsBinaryTlv.MAGIC)
        out.putShort(ParamsBinaryTlv.WIRE_VERSION.toShort())
        out.putShort(modeFlags.toShort())
        out.putInt(recordCount)
        out.putInt(body.size)
        out.put(body)
        return out.array()
    }
}

private const val LOCAL_MASKS_BLOB_VERSION = 1
private const val SPOT_HEAL_BLOB_VERSION = 1

internal enum class InputProfileTlvSource(val code: Long) { NONE(0L), DCP_FILE(1L), DNG_EMBEDDED(2L) }

internal data class InputProfileTlvState(
    val source: InputProfileTlvSource = InputProfileTlvSource.NONE,
    val path: String? = null,
    val sha256: String? = null,
    val name: String? = null,
    val cameraModel: String? = null,
    val dngIndex: Int = 0,
    val flags: Long = 3L,
)

internal class ParamsCanonicalState private constructor(
    val mode: TlvMode,
    val records: LinkedHashMap<Int, TlvRecord>,
    val hsl: FloatArray,
    val hdrCamDevPresent: Boolean,
    val inputProfileState: InputProfileTlvState = InputProfileTlvState(),
    val captureSharpeningState: CaptureSharpeningSettings = CaptureSharpeningSettings(),
) {
    companion object {
        fun fromSdr(
            settings: EditSettings,
            isRaster: Boolean,
            lutPath: String? = null,
            includeDenoise: Boolean = true,
            outputSharpening: OutputSharpening = OutputSharpening.OFF,
            outputFormat: ExportFormat? = null,
            tiffCompression: TiffCompression = TiffCompression.DEFLATE,
            exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
            inputProfilePath: String? = null,
            includeInputProfile: Boolean = true,
        ): ParamsCanonicalState {
            val scale = settings.recipeScale
            val clampedStrength = settings.strength.coerceIn(0f, 2f)
            val rasterRelativeWb = isRaster && settings.recipeID == null && (settings.temperature != 6500f || settings.tint != 0f)
            val hasLut = !lutPath.isNullOrEmpty()
            val exposureMode = if (isRaster) 2 else settings.exposureMode.coerceIn(0, 3)

            val wbMode: Long
            val wbTemp: Float
            val wbTint: Float
            val mrActive: Boolean
            val mrStrength: Float
            val mrCustomWb: Boolean
            val mrTemp: Float
            val mrTint: Float
            when {
                rasterRelativeWb -> {
                    wbMode = 4L
                    wbTemp = settings.temperature
                    wbTint = settings.tint
                    mrActive = false
                    mrStrength = 1f
                    mrCustomWb = false
                    mrTemp = 6500f
                    mrTint = 0f
                }
                isRaster -> {
                    wbMode = 0L
                    wbTemp = 6500f
                    wbTint = 0f
                    mrActive = false
                    mrStrength = 1f
                    mrCustomWb = false
                    mrTemp = 6500f
                    mrTint = 0f
                }
                settings.recipeID != null -> {
                    val effectiveTemp = if (settings.customWb) settings.temperature else 6500f
                    val effectiveTint = if (!settings.customWb && (clampedStrength == 0f || settings.tint == 0f)) 0f else settings.tint
                    wbMode = 0L
                    wbTemp = 6500f
                    wbTint = 0f
                    mrActive = true
                    mrStrength = clampedStrength
                    mrCustomWb = settings.customWb
                    mrTemp = effectiveTemp
                    mrTint = effectiveTint
                }
                settings.customWb -> {
                    wbMode = 3L
                    wbTemp = settings.temperature
                    wbTint = settings.tint
                    mrActive = false
                    mrStrength = 1f
                    mrCustomWb = false
                    mrTemp = 6500f
                    mrTint = 0f
                }
                else -> {
                    wbMode = 0L
                    wbTemp = 6500f
                    wbTint = 0f
                    mrActive = false
                    mrStrength = 1f
                    mrCustomWb = false
                    mrTemp = 6500f
                    mrTint = 0f
                }
            }

            val contrastVal = (if (scale == 1f) settings.contrast else 1f + (settings.contrast - 1f) * scale).coerceIn(0f, 2f)
            val saturationVal = (if (scale == 1f) settings.saturation else 1f + (settings.saturation - 1f) * scale).coerceIn(0f, 2f)
            val highlightsVal = (settings.highlights * scale).canonicalZero().coerceIn(-1f, 1f)
            val shadowsVal = (settings.shadows * scale).coerceIn(-1f, 1f)
            val exposureEv = (settings.exposure * scale).coerceIn(-20f, 20f)
            val renderCurve = settings.renderCurve
            val grading = settings.renderColorGrading
            val renderCal = settings.renderCalibration
            val renderSc = settings.renderSelectiveColor
            val renderOptics = settings.renderFilmOptics
            val renderEff = settings.renderEffects
            val renderTex = settings.renderTexture
            val hslArr = settings.renderHsl.packed().also { arr ->
                for (i in arr.indices) arr[i] = arr[i].canonicalZero()
            }

            val effectiveTiffCompression = if (outputFormat == ExportFormat.TIFF) tiffCompression else TiffCompression.DEFLATE
            val effectiveColorSpace = if (outputFormat == ExportFormat.DNG) ExportColorSpace.SRGB else exportColorSpace
            val hasV24OutputOptions = outputFormat == ExportFormat.TIFF ||
                effectiveTiffCompression != TiffCompression.DEFLATE ||
                effectiveColorSpace != ExportColorSpace.SRGB

            val activeInputProfile = if (
                includeInputProfile &&
                !isRaster &&
                settings.processing.supportsRawFrontEndV4 &&
                settings.inputProfile != null &&
                settings.inputProfile.isValid &&
                (settings.inputProfile.source != com.rawlab.android.settings.CameraInputProfileSource.DCP_FILE ||
                    !inputProfilePath.isNullOrEmpty())
            ) {
                settings.inputProfile
            } else {
                null
            }
            val sendsInputProfile = activeInputProfile != null
            val inputProfileTlv = if (activeInputProfile != null) {
                val src = when (activeInputProfile.source) {
                    com.rawlab.android.settings.CameraInputProfileSource.DCP_FILE -> InputProfileTlvSource.DCP_FILE
                    com.rawlab.android.settings.CameraInputProfileSource.DNG_EMBEDDED -> InputProfileTlvSource.DNG_EMBEDDED
                }
                InputProfileTlvState(
                    source = src,
                    path = if (src == InputProfileTlvSource.DCP_FILE) inputProfilePath else null,
                    sha256 = activeInputProfile.sha256?.takeIf { it.isNotEmpty() },
                    name = activeInputProfile.profileName?.takeIf { it.isNotEmpty() },
                    cameraModel = activeInputProfile.uniqueCameraModel?.takeIf { it.isNotEmpty() },
                    dngIndex = activeInputProfile.dngProfileIndex ?: 0,
                    flags = activeInputProfile.flagBitmask,
                )
            } else {
                InputProfileTlvState()
            }

            val csState = if (!isRaster && settings.processing.supportsRawFrontEndV4) settings.effectiveCaptureSharpening.canonicalZeros() else CaptureSharpeningSettings()
            val requiresCsV27 = csState.requiresSchemaV27; val rawDetailOff = csState.isLegacyV4SimpleOff()
            val activeV22 = !settings.localMasks.isDefault || !settings.spotHeal.isDefault
            val activeV14 = !renderCal.isDefault || !settings.pointColor.isDefault ||
                !renderSc.isDefault || !settings.bwMixer.isDefault || renderTex != 0f ||
                !settings.sharpenV2.isDefault || settings.lens.hasDefringe || !renderOptics.isDefault ||
                renderEff.grainToneCurve != GrainToneCurve.LEGACY ||
                renderEff.grainFormatPreset != GrainFormatPreset.CUSTOM
            val schemaVersion = when {
                settings.localMasks.hasRaster -> 28L
                requiresCsV27 -> 27L
                sendsInputProfile -> 25L
                hasV24OutputOptions -> 24L
                rawDetailOff -> 23L
                activeV22 -> 22L
                activeV14 -> 20L
                renderCurve.hasFreeEndpointX -> 18L
                else -> 17L
            }
            val outputFormatCode = when (outputFormat) {
                ExportFormat.PNG -> 1L
                ExportFormat.DNG -> 4L
                ExportFormat.TIFF -> 5L
                else -> 0L
            }

            val rec = RecordAssembler()
            rec.u32(TlvTag.SCHEMA_VERSION, schemaVersion)
            rec.u32(TlvTag.PROCESSING_VERSION, settings.processing.version.toLong())
            rec.u32(TlvTag.X3F_MODE, if (sendsInputProfile) 0L else settings.x3fMode.nativeValue.toLong())
            rec.utf8(TlvTag.INPUT_PATH, "")
            rec.bool(TlvTag.RASTER_INPUT, isRaster)
            rec.utf8(TlvTag.OUTPUT_PATH, "")
            rec.u32(TlvTag.OUTPUT_FORMAT, outputFormatCode)
            rec.u32(TlvTag.JPEG_QUALITY, com.rawlab.android.format.ExportJpegQuality.DEFAULT.toLong())
            rec.u32(TlvTag.OUTPUT_LONG_EDGE, 0L)
            rec.u32(TlvTag.OUTPUT_SHARPENING, outputSharpening.nativeValue.toLong())
            rec.u32(TlvTag.TIFF_COMPRESSION, effectiveTiffCompression.nativeValue.toLong())
            rec.u32(TlvTag.EXPORT_COLOR_SPACE, effectiveColorSpace.nativeValue.toLong())

            if (hasLut) rec.utf8(TlvTag.LOOK_PATH, lutPath!!) else rec.nullUtf8(TlvTag.LOOK_PATH)
            rec.f32(TlvTag.LOOK_STRENGTH, if (hasLut) clampedStrength else 0f)
            rec.bool(TlvTag.MASTER_RECIPE_ACTIVE, mrActive)
            rec.f32(TlvTag.MASTER_RECIPE_STRENGTH, mrStrength)
            rec.bool(TlvTag.MASTER_RECIPE_CUSTOM_WB, mrCustomWb)
            rec.f32(TlvTag.MASTER_RECIPE_TEMP_KELVIN, mrTemp)
            rec.f32(TlvTag.MASTER_RECIPE_TINT, mrTint)
            rec.u32(TlvTag.MASTER_RECIPE_WB_POLICY, 0L)

            rec.f32(TlvTag.EXPOSURE_EV, exposureEv)
            rec.u32(TlvTag.EXPOSURE_MODE, exposureMode.toLong())
            rec.f32(TlvTag.BRIGHTNESS, 1.0f)
            rec.f32(TlvTag.CONTRAST, contrastVal)
            rec.f32(TlvTag.HIGHLIGHTS, highlightsVal)
            rec.f32(TlvTag.SHADOWS, shadowsVal)
            rec.f32(TlvTag.S_CURVE, settings.renderToneCurve)
            rec.toneCurve(TlvTag.TONE_CURVE_MASTER, renderCurve.master)
            rec.toneCurve(TlvTag.TONE_CURVE_RED, renderCurve.channels.red)
            rec.toneCurve(TlvTag.TONE_CURVE_GREEN, renderCurve.channels.green)
            rec.toneCurve(TlvTag.TONE_CURVE_BLUE, renderCurve.channels.blue)
            rec.bool(TlvTag.CURVE_APPLY_TO_LUMINOSITY, renderCurve.applyToLuminosity)
            rec.parametricCurve(renderCurve.parametric)
            rec.f32(TlvTag.TONE_BLACK_POINT, settings.renderBlackPoint / 100f)
            rec.f32(TlvTag.TONE_WHITE_POINT, settings.renderWhitePoint / 100f)
            rec.f32(TlvTag.COLOR_VIBRANCE, settings.renderVibrance / 100f)

            rec.u32(TlvTag.WB_MODE, wbMode)
            rec.f32(TlvTag.WB_TEMP_KELVIN, wbTemp)
            rec.f32(TlvTag.WB_TINT, wbTint)
            rec.f32(TlvTag.SATURATION, saturationVal)
            rec.gradingWheel(TlvTag.GRADING_SHADOWS, grading.shadows)
            rec.gradingWheel(TlvTag.GRADING_MIDTONES, grading.midtones)
            rec.gradingWheel(TlvTag.GRADING_HIGHLIGHTS, grading.highlights)
            rec.gradingWheel(TlvTag.GRADING_GLOBAL, grading.global)
            rec.f32(TlvTag.GRADING_BLENDING, grading.blending)
            rec.f32(TlvTag.GRADING_BALANCE, grading.balance)

            rec.f32(TlvTag.CAL_SHADOW_TINT, renderCal.shadowTint)
            rec.f32(TlvTag.CAL_RED_HUE, renderCal.redHue)
            rec.f32(TlvTag.CAL_RED_SAT, renderCal.redSaturation)
            rec.f32(TlvTag.CAL_GREEN_HUE, renderCal.greenHue)
            rec.f32(TlvTag.CAL_GREEN_SAT, renderCal.greenSaturation)
            rec.f32(TlvTag.CAL_BLUE_HUE, renderCal.blueHue)
            rec.f32(TlvTag.CAL_BLUE_SAT, renderCal.blueSaturation)
            rec.pointColor(settings.pointColor)
            rec.selectiveColor(renderSc)
            rec.bool(TlvTag.BW_ENABLED, settings.bwMixer.enabled)
            rec.bwMixer(settings.bwMixer)

            rec.f32(TlvTag.VIGNETTE_AMOUNT, renderEff.vignetteAmount)
            rec.f32(TlvTag.VIGNETTE_MIDPOINT, renderEff.vignetteMidpoint)
            rec.f32(TlvTag.VIGNETTE_ROUNDNESS, renderEff.vignetteRoundness)
            rec.f32(TlvTag.VIGNETTE_FEATHER, renderEff.vignetteFeather)
            rec.f32(TlvTag.VIGNETTE_HIGHLIGHTS, renderEff.vignetteHighlights)
            rec.f32(TlvTag.GRAIN_AMOUNT, renderEff.grainAmount)
            rec.f32(TlvTag.GRAIN_SIZE, renderEff.grainSize)
            rec.f32(TlvTag.GRAIN_ROUGHNESS, renderEff.grainRoughness)
            rec.u32(TlvTag.GRAIN_TONE_CURVE, grainToneCurveCode(renderEff.grainToneCurve))
            rec.u32(TlvTag.GRAIN_FORMAT_PRESET, grainFormatPresetCode(renderEff.grainFormatPreset))

            rec.f32(TlvTag.ATMOSPHERE_CLARITY, settings.renderClarity / 100f)
            rec.f32(TlvTag.ATMOSPHERE_DEHAZE, settings.renderDehaze / 100f)
            rec.f32(TlvTag.ATMOSPHERE_TEXTURE, renderTex / 100f)
            rec.f32(TlvTag.HALATION_AMOUNT, renderOptics.halationAmount)
            rec.f32(TlvTag.HALATION_THRESHOLD, renderOptics.halationThreshold)
            rec.f32(TlvTag.HALATION_RADIUS, renderOptics.halationRadius)
            rec.f32(TlvTag.HALATION_HUE, renderOptics.halationHue)
            rec.f32(TlvTag.BLOOM_AMOUNT, renderOptics.bloomAmount)
            rec.f32(TlvTag.BLOOM_THRESHOLD, renderOptics.bloomThreshold)
            rec.f32(TlvTag.BLOOM_RADIUS, renderOptics.bloomRadius)

            rec.f32(TlvTag.SHARPENING, settings.sharpening.coerceIn(0f, 2f))
            rec.bool(TlvTag.SHARPEN_V2_LUMINANCE, settings.sharpenV2.luminanceV2)
            rec.f32(TlvTag.SHARPEN_V2_RADIUS, settings.sharpenV2.radius)
            rec.f32(TlvTag.SHARPEN_V2_DETAIL, settings.sharpenV2.detail)
            rec.f32(TlvTag.SHARPEN_V2_MASKING, settings.sharpenV2.masking)
            rec.i32(TlvTag.RAW_NOISE_REDUCTION, 0)
            rec.i32(TlvTag.CHROMA_DENOISE, if (includeDenoise) settings.displayChromaDenoise else 0)
            if (includeDenoise) {
                rec.wavelet(settings.denoise.enabled, settings.denoise.luma, settings.denoise.chroma, settings.denoise.coarse)
            } else {
                rec.wavelet(false, 0f, 46f, 50f)
            }

            addGeometry(rec, settings.geometry)

            rec.bool(TlvTag.LENS_DISTORTION, settings.lens.distortion)
            rec.bool(TlvTag.LENS_TCA, settings.lens.tca)
            rec.bool(TlvTag.LENS_VIGNETTING, settings.lens.vignetting)
            rec.bool(TlvTag.LENS_AUTO_CROP, settings.lens.autoCrop)
            val lensProfileId = settings.lens.coreProfileId
            if (lensProfileId.isEmpty()) rec.nullUtf8(TlvTag.LENS_PROFILE_ID) else rec.utf8(TlvTag.LENS_PROFILE_ID, lensProfileId)
            rec.f32(TlvTag.DEFRINGE_PURPLE_AMOUNT, settings.lens.defringePurpleAmount)
            rec.f32(TlvTag.DEFRINGE_PURPLE_HUE, settings.lens.defringePurpleHue)
            rec.f32(TlvTag.DEFRINGE_GREEN_AMOUNT, settings.lens.defringeGreenAmount)
            rec.f32(TlvTag.DEFRINGE_GREEN_HUE, settings.lens.defringeGreenHue)
            if (!settings.localMasks.isDefault) {
                rec.blob(TlvTag.LOCAL_MASKS, ParamsBinaryTlv.encodeLocalMasksBlob(settings.localMasks))
            }
            if (!settings.spotHeal.isDefault) {
                rec.blob(TlvTag.SPOT_HEAL, ParamsBinaryTlv.encodeSpotHealBlob(settings.spotHeal))
            }

            return ParamsCanonicalState(TlvMode.SDR, rec.map, hslArr, hdrCamDevPresent = false,
                inputProfileState = inputProfileTlv, captureSharpeningState = csState)
        }

        fun fromHdr(
            settings: HDRSettings,
            isCameraRaw: Boolean = false,
            isProRaw: Boolean = false,
            lookDirectory: File? = null,
            outputSharpening: OutputSharpening = OutputSharpening.OFF,
            camera: HDRCameraDevelopmentSettings? = null,
            profileDirectory: File? = null,
            cameraProcessingVersion: Int? = null,
            useCameraAi: Boolean = false,
            cameraRawDetail: Boolean = true, cameraCaptureSharpening: CaptureSharpeningSettings? = null,
        ): ParamsCanonicalState {
            val effectiveVersion = maxOf(settings.processingVersion, if (outputSharpening != OutputSharpening.OFF) 9 else 1)
            val schemaVersion = when (effectiveVersion) {
                10 -> 19L
                9 -> 16L
                8 -> 15L
                1 -> 6L
                else -> (effectiveVersion + 6).toLong()
            }
            val tone = settings.toneSettings
            val color = settings.colorSettings
            val rendition = settings.renditionSettings
            val effects = settings.effectSettings
            val detail = settings.detailSettings
            val look = settings.lookSettings
            val hslArr = if (effectiveVersion >= 3) {
                color.hsl.packed().also { arr -> for (i in arr.indices) arr[i] = arr[i].canonicalZero() }
            } else {
                FloatArray(24)
            }
            val lookAsset = if (effectiveVersion >= 7) look.asset(lookDirectory)?.absolutePath else null
            val lookSha = if (effectiveVersion >= 7) look.sha256 else null

            val rec = RecordAssembler()
            rec.u32(TlvTag.SCHEMA_VERSION, schemaVersion)
            rec.utf8(TlvTag.INPUT_PATH, "")
            rec.utf8(TlvTag.OUTPUT_PATH, "")
            rec.u32(TlvTag.OUTPUT_FORMAT, 0L)
            rec.u32(TlvTag.JPEG_QUALITY, com.rawlab.android.format.ExportJpegQuality.DEFAULT.toLong())
            rec.u32(TlvTag.OUTPUT_LONG_EDGE, 0L)
            rec.u32(TlvTag.OUTPUT_SHARPENING, outputSharpening.nativeValue.toLong())

            if (lookAsset.isNullOrEmpty()) rec.nullUtf8(TlvTag.LOOK_PATH) else rec.utf8(TlvTag.LOOK_PATH, lookAsset)
            rec.f32(TlvTag.LOOK_STRENGTH, if (effectiveVersion >= 7) look.strength else 0f)

            rec.f32(TlvTag.EXPOSURE_EV, settings.exposure)
            rec.f32(TlvTag.CONTRAST, 1f + settings.contrast / 100f)
            rec.f32(TlvTag.HIGHLIGHTS, -settings.highlights / 100f)
            rec.f32(TlvTag.SHADOWS, settings.shadows / 100f)
            rec.f32(
                TlvTag.S_CURVE,
                if (effectiveVersion >= 2 && tone.curve.mode != com.rawlab.android.settings.ToneCurveMode.CUSTOM) {
                    tone.curveStrength / 100f
                } else {
                    0f
                },
            )
            if (effectiveVersion >= 2) {
                rec.toneCurve(TlvTag.TONE_CURVE_MASTER, tone.curve.master)
                if (effectiveVersion >= 8) {
                    rec.toneCurve(TlvTag.TONE_CURVE_RED, tone.curve.channels.red)
                    rec.toneCurve(TlvTag.TONE_CURVE_GREEN, tone.curve.channels.green)
                    rec.toneCurve(TlvTag.TONE_CURVE_BLUE, tone.curve.channels.blue)
                } else {
                    rec.toneCurve(TlvTag.TONE_CURVE_RED, ToneCurveShape())
                    rec.toneCurve(TlvTag.TONE_CURVE_GREEN, ToneCurveShape())
                    rec.toneCurve(TlvTag.TONE_CURVE_BLUE, ToneCurveShape())
                }
                rec.bool(TlvTag.CURVE_APPLY_TO_LUMINOSITY, effectiveVersion >= 9 && tone.curve.applyToLuminosity)
                if (effectiveVersion >= 9) {
                    rec.parametricCurve(tone.curve.parametric)
                } else {
                    rec.parametricCurve(ToneCurveParametric())
                }
                rec.f32(TlvTag.TONE_BLACK_POINT, tone.blackPoint / 100f)
                rec.f32(TlvTag.TONE_WHITE_POINT, tone.whitePoint / 100f)
            } else {
                rec.toneCurve(TlvTag.TONE_CURVE_MASTER, ToneCurveShape())
                rec.toneCurve(TlvTag.TONE_CURVE_RED, ToneCurveShape())
                rec.toneCurve(TlvTag.TONE_CURVE_GREEN, ToneCurveShape())
                rec.toneCurve(TlvTag.TONE_CURVE_BLUE, ToneCurveShape())
                rec.bool(TlvTag.CURVE_APPLY_TO_LUMINOSITY, false)
                rec.parametricCurve(ToneCurveParametric())
                rec.f32(TlvTag.TONE_BLACK_POINT, 0f)
                rec.f32(TlvTag.TONE_WHITE_POINT, 0f)
            }

            rec.f32(TlvTag.COLOR_VIBRANCE, if (effectiveVersion >= 3) color.vibrance / 100f else 0f)
            rec.f32(TlvTag.SATURATION, 1f + settings.saturation / 100f)
            if (effectiveVersion >= 3) {
                rec.gradingWheel(TlvTag.GRADING_SHADOWS, color.grading.shadows)
                rec.gradingWheel(TlvTag.GRADING_MIDTONES, color.grading.midtones)
                rec.gradingWheel(TlvTag.GRADING_HIGHLIGHTS, color.grading.highlights)
                rec.gradingWheel(TlvTag.GRADING_GLOBAL, color.grading.global)
                rec.f32(TlvTag.GRADING_BLENDING, color.grading.blending)
                rec.f32(TlvTag.GRADING_BALANCE, color.grading.balance)
            } else {
                val g = ColorGradingSettings()
                rec.gradingWheel(TlvTag.GRADING_SHADOWS, g.shadows)
                rec.gradingWheel(TlvTag.GRADING_MIDTONES, g.midtones)
                rec.gradingWheel(TlvTag.GRADING_HIGHLIGHTS, g.highlights)
                rec.gradingWheel(TlvTag.GRADING_GLOBAL, g.global)
                rec.f32(TlvTag.GRADING_BLENDING, g.blending)
                rec.f32(TlvTag.GRADING_BALANCE, g.balance)
            }

            if (effectiveVersion >= 5) {
                rec.f32(TlvTag.VIGNETTE_AMOUNT, effects.vignetteAmount)
                rec.f32(TlvTag.VIGNETTE_MIDPOINT, effects.vignetteMidpoint)
                rec.f32(TlvTag.VIGNETTE_ROUNDNESS, effects.vignetteRoundness)
                rec.f32(TlvTag.VIGNETTE_FEATHER, effects.vignetteFeather)
                rec.f32(TlvTag.VIGNETTE_HIGHLIGHTS, effects.vignetteHighlights)
                rec.f32(TlvTag.GRAIN_AMOUNT, effects.grainAmount)
                rec.f32(TlvTag.GRAIN_SIZE, effects.grainSize)
                rec.f32(TlvTag.GRAIN_ROUGHNESS, effects.grainRoughness)
            } else {
                rec.f32(TlvTag.VIGNETTE_AMOUNT, 0f)
                rec.f32(TlvTag.VIGNETTE_MIDPOINT, 50f)
                rec.f32(TlvTag.VIGNETTE_ROUNDNESS, 0f)
                rec.f32(TlvTag.VIGNETTE_FEATHER, 50f)
                rec.f32(TlvTag.VIGNETTE_HIGHLIGHTS, 0f)
                rec.f32(TlvTag.GRAIN_AMOUNT, 0f)
                rec.f32(TlvTag.GRAIN_SIZE, 25f)
                rec.f32(TlvTag.GRAIN_ROUGHNESS, 50f)
            }

            addGeometry(rec, settings.geometry)

            rec.u32(TlvTag.HDR_PROCESSING_VERSION, effectiveVersion.toLong())
            val inputTypeCode = when {
                isProRaw -> 2L
                isCameraRaw || camera != null -> 1L
                else -> 0L
            }
            rec.u32(TlvTag.HDR_INPUT_TYPE, inputTypeCode)
            rec.f32(TlvTag.HDR_RELATIVE_TEMP, settings.temperature)
            rec.f32(TlvTag.HDR_RELATIVE_TINT, settings.tint)
            if (effectiveVersion >= 4) {
                rec.f32(TlvTag.HDR_PEAK_LIMIT_EV, rendition.peakLimitEV)
                rec.f32(TlvTag.HDR_SDR_EXPOSURE_EV, rendition.sdrExposureEV)
                rec.f32(TlvTag.HDR_SDR_CONTRAST, rendition.sdrContrast / 100f)
                rec.f32(TlvTag.HDR_SDR_SATURATION, rendition.sdrSaturation / 100f)
            } else {
                rec.f32(TlvTag.HDR_PEAK_LIMIT_EV, 0f)
                rec.f32(TlvTag.HDR_SDR_EXPOSURE_EV, 0f)
                rec.f32(TlvTag.HDR_SDR_CONTRAST, 0f)
                rec.f32(TlvTag.HDR_SDR_SATURATION, 0f)
            }
            if (effectiveVersion >= 6) {
                rec.f32(TlvTag.HDR_SHARPENING, detail.sharpening)
                rec.f32(TlvTag.HDR_CLARITY, detail.clarity)
                rec.f32(TlvTag.HDR_DEHAZE, detail.dehaze)
                rec.f32(TlvTag.HDR_DENOISE, detail.denoise)
            } else {
                rec.f32(TlvTag.HDR_SHARPENING, 0f)
                rec.f32(TlvTag.HDR_CLARITY, 0f)
                rec.f32(TlvTag.HDR_DEHAZE, 0f)
                rec.f32(TlvTag.HDR_DENOISE, 0f)
            }
            if (lookSha.isNullOrEmpty()) rec.nullUtf8(TlvTag.HDR_LOOK_SHA256) else rec.utf8(TlvTag.HDR_LOOK_SHA256, lookSha)
            rec.bool(TlvTag.HDR_OUTPUT_ENABLED, true)
            rec.u32(TlvTag.HDR_BASE_COLOR, 1L)

            val camDevPresent = camera != null
            var hdrCsState = CaptureSharpeningSettings()
            rec.bool(TlvTag.HDR_CAMDEV_PRESENT, camDevPresent)
            if (camera != null) {
                rec.u32(TlvTag.HDR_CAMDEV_WB_MODE, if (camera.customWhiteBalance) 1L else 0L)
                rec.f32(TlvTag.HDR_CAMDEV_TEMPERATURE, if (camera.customWhiteBalance) camera.temperature else 0f)
                rec.f32(TlvTag.HDR_CAMDEV_TINT, if (camera.customWhiteBalance) camera.tint else 0f)
                rec.u32(TlvTag.HDR_CAMDEV_EXPOSURE_REF, if (camera.sensorExposure) 1L else 0L)
                rec.u32(TlvTag.HDR_CAMDEV_FBDD_LEVEL, camera.fbddLevel.toLong())
                rec.bool(TlvTag.HDR_CAMDEV_LENS_DISTORTION, camera.lensDistortion)
                rec.bool(TlvTag.HDR_CAMDEV_LENS_TCA, camera.lensTca)
                rec.bool(TlvTag.HDR_CAMDEV_LENS_VIGNETTING, camera.lensVignetting)
                rec.bool(TlvTag.HDR_CAMDEV_LENS_AUTO_CROP, camera.lensAutoCrop)
                val camLensId = camera.lensProfile.orEmpty()
                if (camLensId.isEmpty()) rec.nullUtf8(TlvTag.HDR_CAMDEV_LENS_PROFILE_ID) else rec.utf8(TlvTag.HDR_CAMDEV_LENS_PROFILE_ID, camLensId)
                val profile = camera.cameraProfile
                if (profile != null) {
                    val assetPath = if (profileDirectory != null) {
                        profile.asset(profileDirectory).absolutePath
                    } else {
                        "${profile.sha256}.profile"
                    }
                    rec.utf8(TlvTag.HDR_CAMDEV_CAMERA_PROFILE_PATH, assetPath)
                    rec.utf8(TlvTag.HDR_CAMDEV_CAMERA_PROFILE_SHA256, profile.sha256)
                } else {
                    rec.nullUtf8(TlvTag.HDR_CAMDEV_CAMERA_PROFILE_PATH)
                    rec.nullUtf8(TlvTag.HDR_CAMDEV_CAMERA_PROFILE_SHA256)
                }
                rec.bool(TlvTag.HDR_CAMDEV_USE_AI, useCameraAi)
                val effectiveCamVersion = (cameraProcessingVersion ?: 3).coerceIn(1, com.rawlab.android.settings.ProcessingIdentity.MAX_SUPPORTED_VERSION)
                rec.u32(TlvTag.HDR_CAMDEV_PROCESSING_VERSION, effectiveCamVersion.toLong())
                hdrCsState = if (com.rawlab.android.settings.ProcessingIdentity.supportsRawFrontEndV4(effectiveCamVersion)) (cameraCaptureSharpening ?: CaptureSharpeningSettings(enabled = cameraRawDetail)).canonicalZeros() else CaptureSharpeningSettings()
            }

            return ParamsCanonicalState(TlvMode.HDR, rec.map, hslArr, hdrCamDevPresent = camDevPresent, captureSharpeningState = hdrCsState)
        }

        private fun addGeometry(rec: RecordAssembler, geometry: GeometrySettings) {
            rec.f32(TlvTag.CROP_X, geometry.cropX)
            rec.f32(TlvTag.CROP_Y, geometry.cropY)
            rec.f32(TlvTag.CROP_WIDTH, geometry.cropWidth)
            rec.f32(TlvTag.CROP_HEIGHT, geometry.cropHeight)
            rec.i32(TlvTag.QUARTER_TURNS, geometry.quarterTurns)
            rec.bool(TlvTag.FLIP_HORIZONTAL, geometry.flipHorizontal)
            rec.bool(TlvTag.FLIP_VERTICAL, geometry.flipVertical)
            rec.f32(TlvTag.STRAIGHTEN_DEGREES, geometry.straightenDegrees)
            rec.f32(TlvTag.PERSPECTIVE_HORIZONTAL, geometry.perspectiveHorizontal)
            rec.f32(TlvTag.PERSPECTIVE_VERTICAL, geometry.perspectiveVertical)
        }

        private fun grainToneCurveCode(curve: GrainToneCurve): Long = when (curve) {
            GrainToneCurve.LEGACY -> 0L
            GrainToneCurve.NEGATIVE_ASYMMETRIC -> 1L
        }

        private fun grainFormatPresetCode(preset: GrainFormatPreset): Long = when (preset) {
            GrainFormatPreset.CUSTOM -> 0L
            GrainFormatPreset.FILM_135 -> 1L
            GrainFormatPreset.FILM_120 -> 2L
        }
    }
}

private class RecordAssembler {
    val map = LinkedHashMap<Int, TlvRecord>()

    fun bool(tag: Int, v: Boolean) {
        map[tag] = TlvRecord(tag, TlvValueType.BOOL, false, byteArrayOf(if (v) 1 else 0))
    }

    fun u32(tag: Int, v: Long) {
        val b = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v.toInt()).array()
        map[tag] = TlvRecord(tag, TlvValueType.U32, false, b)
    }

    fun i32(tag: Int, v: Int) {
        val b = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v).array()
        map[tag] = TlvRecord(tag, TlvValueType.I32, false, b)
    }

    fun f32(tag: Int, v: Float) {
        require(v.isFinite()) { "Non-finite float for tag 0x${tag.toString(16)}" }
        val b = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putFloat(v.canonicalZero()).array()
        map[tag] = TlvRecord(tag, TlvValueType.F32, false, b)
    }

    fun utf8(tag: Int, v: String) {
        require('\u0000' !in v) { "NUL disallowed in UTF8 tag 0x${tag.toString(16)}" }
        val bytes = v.toByteArray(Charsets.UTF_8)
        require(bytes.size <= ParamsBinaryTlv.MAX_STRING_BYTES) {
            "UTF8 exceeds ${ParamsBinaryTlv.MAX_STRING_BYTES} bytes for tag 0x${tag.toString(16)}"
        }
        map[tag] = TlvRecord(tag, TlvValueType.UTF8, false, bytes)
    }

    fun nullUtf8(tag: Int) {
        map[tag] = TlvRecord(tag, TlvValueType.UTF8, true, ByteArray(0))
    }

    fun blob(tag: Int, data: ByteArray) {
        map[tag] = TlvRecord(tag, TlvValueType.BLOB, false, data)
    }

    fun toneCurve(tag: Int, shape: ToneCurveShape) {
        val buf = ByteBuffer.allocate(8 + shape.points.size * 16).order(ByteOrder.LITTLE_ENDIAN)
        buf.putInt(shape.mode.nativeValue)
        buf.putInt(shape.points.size)
        for (p in shape.points) {
            buf.putDouble(p.x.canonicalZero())
            buf.putDouble(p.y.canonicalZero())
        }
        map[tag] = TlvRecord(tag, TlvValueType.BLOB, false, buf.array())
    }

    fun parametricCurve(p: ToneCurveParametric) {
        val buf = ByteBuffer.allocate(28).order(ByteOrder.LITTLE_ENDIAN)
        buf.putFloat(p.highlights.toFloat().canonicalZero())
        buf.putFloat(p.lights.toFloat().canonicalZero())
        buf.putFloat(p.darks.toFloat().canonicalZero())
        buf.putFloat(p.shadows.toFloat().canonicalZero())
        buf.putFloat(p.splitShadow.toFloat().canonicalZero())
        buf.putFloat(p.splitMidtone.toFloat().canonicalZero())
        buf.putFloat(p.splitHighlight.toFloat().canonicalZero())
        map[TlvTag.PARAMETRIC_CURVE] = TlvRecord(TlvTag.PARAMETRIC_CURVE, TlvValueType.BLOB, false, buf.array())
    }

    fun gradingWheel(tag: Int, w: ColorGradingWheel) {
        val buf = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN)
        val hue = if (w.hue == 360f) 0f else w.hue.canonicalZero()
        buf.putFloat(hue)
        buf.putFloat(w.saturation.canonicalZero())
        buf.putFloat(w.luminance.canonicalZero())
        map[tag] = TlvRecord(tag, TlvValueType.BLOB, false, buf.array())
    }

    fun pointColor(pc: PointColorSettings) {
        val swatches = pc.swatches
        val buf = ByteBuffer.allocate(4 + swatches.size * 48).order(ByteOrder.LITTLE_ENDIAN)
        buf.putInt(swatches.size)
        for (sw in swatches) {
            val hue = if (sw.srcHue == 360f) 0f else sw.srcHue.canonicalZero()
            buf.putFloat(hue)
            buf.putFloat(sw.srcSaturation.canonicalZero())
            buf.putFloat(sw.srcLuminance.canonicalZero())
            buf.putFloat(sw.hueShift.canonicalZero())
            buf.putFloat(sw.saturationShift.canonicalZero())
            buf.putFloat(sw.luminanceShift.canonicalZero())
            buf.putFloat(sw.variance.canonicalZero())
            buf.putFloat(sw.range.canonicalZero())
            buf.putFloat(sw.hueRange.canonicalZero())
            buf.putFloat(sw.satRange.canonicalZero())
            buf.putFloat(sw.lumRange.canonicalZero())
            buf.put((if (sw.enabled) 1 else 0).toByte())
            buf.put(0)
            buf.put(0)
            buf.put(0)
        }
        map[TlvTag.POINT_COLOR] = TlvRecord(TlvTag.POINT_COLOR, TlvValueType.BLOB, false, buf.array())
    }

    fun selectiveColor(sc: SelectiveColorSettings) {
        val buf = ByteBuffer.allocate(148).order(ByteOrder.LITTLE_ENDIAN)
        buf.putInt(if (sc.method == SelectiveColorMethod.ABSOLUTE) 1 else 0)
        val b = sc.bands
        val ordered = listOf(b.reds, b.yellows, b.greens, b.cyans, b.blues, b.magentas, b.whites, b.neutrals, b.blacks)
        for (band in ordered) {
            buf.putFloat(band.cyan.canonicalZero())
            buf.putFloat(band.magenta.canonicalZero())
            buf.putFloat(band.yellow.canonicalZero())
            buf.putFloat(band.black.canonicalZero())
        }
        map[TlvTag.SELECTIVE_COLOR] = TlvRecord(TlvTag.SELECTIVE_COLOR, TlvValueType.BLOB, false, buf.array())
    }

    fun bwMixer(bw: BwMixerSettings) {
        val buf = ByteBuffer.allocate(32).order(ByteOrder.LITTLE_ENDIAN)
        val m = bw.mixer
        val weights = floatArrayOf(m.red, m.orange, m.yellow, m.green, m.aqua, m.blue, m.purple, m.magenta)
        for (w in weights) buf.putFloat(w.canonicalZero())
        map[TlvTag.BW_MIXER] = TlvRecord(TlvTag.BW_MIXER, TlvValueType.BLOB, false, buf.array())
    }

    fun wavelet(enabled: Boolean, luma: Float, chroma: Float, coarse: Float) {
        val buf = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN)
        buf.putInt(if (enabled) 1 else 0)
        buf.putFloat(luma.canonicalZero())
        buf.putFloat(chroma.canonicalZero())
        buf.putFloat(coarse.canonicalZero())
        map[TlvTag.WAVELET_DENOISE] = TlvRecord(TlvTag.WAVELET_DENOISE, TlvValueType.BLOB, false, buf.array())
    }
}

internal object ParamsBinaryTlv {
    val MAGIC = byteArrayOf('R'.code.toByte(), 'F'.code.toByte(), 'B'.code.toByte(), '1'.code.toByte())
    const val WIRE_VERSION = 1
    const val FRAME_HEADER_BYTES = 16
    const val RECORD_HEADER_BYTES = 8
    const val MAX_FRAME_BYTES = 1024 * 1024
    const val MAX_STRING_BYTES = 4096
    const val MODE_KIND_HDR = 0x0004
    const val FLAG_IS_NULL = 0x01

    fun encodeFullSnapshot(state: ParamsCanonicalState): ByteArray {
        val fb = TlvFrameBuilder(TlvOp.FULL_SNAPSHOT, state.mode)
        val outputFormatCode = state.records[TlvTag.OUTPUT_FORMAT]?.payload?.takeIf { it.size == 4 }
            ?.let { ByteBuffer.wrap(it).order(ByteOrder.LITTLE_ENDIAN).int } ?: 0
        for ((tag, record) in state.records) {
            if (state.mode == TlvMode.HDR && tag in 0x0801..0x0814 && !state.hdrCamDevPresent) {
                continue
            }
            if (tag == TlvTag.TIFF_COMPRESSION && outputFormatCode != 5 && record.payload.size == 4 &&
                ByteBuffer.wrap(record.payload).order(ByteOrder.LITTLE_ENDIAN).int == 0
            ) {
                continue
            }
            if (tag == TlvTag.EXPORT_COLOR_SPACE && record.payload.size == 4 &&
                ByteBuffer.wrap(record.payload).order(ByteOrder.LITTLE_ENDIAN).int == 0
            ) {
                continue
            }
            fb.addRecord(record)
            if (tag == TlvTag.GRADING_BALANCE) {
                fb.addBlob(TlvTag.HSL_ALL, encodeHslAll(state.hsl))
            }
        }
        if (!state.records.containsKey(TlvTag.GRADING_BALANCE)) {
            fb.addBlob(TlvTag.HSL_ALL, encodeHslAll(state.hsl))
        }
        if (state.mode == TlvMode.SDR && state.inputProfileState.source != InputProfileTlvSource.NONE) {
            appendFullInputProfile(fb, state.inputProfileState)
        }
        if (state.mode == TlvMode.SDR || state.hdrCamDevPresent) {
            CaptureSharpeningTlv.appendFull(fb, state.captureSharpeningState, state.mode == TlvMode.HDR)
        }
        return fb.build()
    }

    fun encodeIncrementalPatch(previous: ParamsCanonicalState, next: ParamsCanonicalState): ByteArray? {
        require(previous.mode == next.mode) {
            "RFB1 incremental patch cannot switch mode (${previous.mode} -> ${next.mode})"
        }
        val fb = TlvFrameBuilder(TlvOp.INCREMENTAL_PATCH, next.mode)

        for ((tag, nextRecord) in next.records) {
            if (next.mode == TlvMode.HDR && tag == TlvTag.HDR_CAMDEV_PRESENT) {
                if (previous.hdrCamDevPresent != next.hdrCamDevPresent) {
                    fb.addBool(TlvTag.HDR_CAMDEV_PRESENT, next.hdrCamDevPresent)
                }
                continue
            }
            if (next.mode == TlvMode.HDR && tag in 0x0801..0x0814) {
                if (!next.hdrCamDevPresent) continue
                if (!previous.hdrCamDevPresent) {
                    fb.addRecord(nextRecord)
                } else {
                    val prevRecord = previous.records[tag]
                    if (!nextRecord.sameValue(prevRecord)) {
                        fb.addRecord(nextRecord)
                    }
                }
                continue
            }
            val prevRecord = previous.records[tag]
            if (!nextRecord.sameValue(prevRecord)) {
                fb.addRecord(nextRecord)
            }
        }
        for ((tag, prevRecord) in previous.records) {
            if (tag !in next.records && (tag == TlvTag.LOCAL_MASKS || tag == TlvTag.SPOT_HEAL)) {
                fb.addNull(tag, prevRecord.valueType)
            }
        }

        if (next.mode == TlvMode.SDR) {
            appendInputProfilePatch(fb, previous.inputProfileState, next.inputProfileState)
            CaptureSharpeningTlv.appendPatch(fb, previous.captureSharpeningState, next.captureSharpeningState, false)
        } else if (next.hdrCamDevPresent) {
            if (!previous.hdrCamDevPresent) CaptureSharpeningTlv.appendFull(fb, next.captureSharpeningState, true)
            else CaptureSharpeningTlv.appendPatch(fb, previous.captureSharpeningState, next.captureSharpeningState, true)
        }

        val changedHsl = ArrayList<Int>(24)
        for (i in 0 until 24) {
            val prevBits = java.lang.Float.floatToRawIntBits(previous.hsl[i].canonicalZero())
            val nextBits = java.lang.Float.floatToRawIntBits(next.hsl[i].canonicalZero())
            if (prevBits != nextBits) {
                changedHsl.add(i)
            }
        }
        if (changedHsl.size in 1..6) {
            for (idx in changedHsl) {
                val axisBase = when (idx / 8) {
                    0 -> TlvTag.HSL_HUE_RED
                    1 -> TlvTag.HSL_SAT_RED
                    else -> TlvTag.HSL_LUM_RED
                }
                fb.addF32(axisBase + (idx % 8), next.hsl[idx])
            }
        } else if (changedHsl.size > 6) {
            fb.addBlob(TlvTag.HSL_ALL, encodeHslAll(next.hsl))
        }

        return if (fb.count == 0) null else fb.build()
    }

    private fun appendNullableUtf8(fb: TlvFrameBuilder, tag: Int, value: String?) {
        if (value.isNullOrEmpty()) {
            fb.addNull(tag, TlvValueType.UTF8)
        } else {
            fb.addUtf8(tag, value)
        }
    }

    private fun appendFullInputProfile(fb: TlvFrameBuilder, ip: InputProfileTlvState) {
        fb.addU32(TlvTag.INPUT_PROFILE_SOURCE, ip.source.code)
        appendNullableUtf8(fb, TlvTag.INPUT_PROFILE_PATH, ip.path)
        appendNullableUtf8(fb, TlvTag.INPUT_PROFILE_SHA256, ip.sha256)
        appendNullableUtf8(fb, TlvTag.INPUT_PROFILE_NAME, ip.name)
        appendNullableUtf8(fb, TlvTag.INPUT_PROFILE_CAMERA_MODEL, ip.cameraModel)
        if (ip.source == InputProfileTlvSource.DNG_EMBEDDED) {
            fb.addU32(TlvTag.INPUT_PROFILE_DNG_INDEX, ip.dngIndex.toLong())
        }
        fb.addU32(TlvTag.INPUT_PROFILE_FLAGS, ip.flags)
    }

    private fun appendInputProfilePatch(
        fb: TlvFrameBuilder,
        prev: InputProfileTlvState,
        next: InputProfileTlvState,
    ) {
        if (prev == next) return
        if (next.source == InputProfileTlvSource.NONE) {
            if (prev.source != InputProfileTlvSource.NONE) {
                fb.addU32(TlvTag.INPUT_PROFILE_SOURCE, InputProfileTlvSource.NONE.code)
            }
            return
        }
        if (prev.source == InputProfileTlvSource.NONE) {
            appendFullInputProfile(fb, next)
            return
        }
        if (prev.source != next.source) {
            fb.addU32(TlvTag.INPUT_PROFILE_SOURCE, next.source.code)
        }
        if (prev.path != next.path || (prev.source == InputProfileTlvSource.DCP_FILE && next.source == InputProfileTlvSource.DNG_EMBEDDED)) {
            appendNullableUtf8(fb, TlvTag.INPUT_PROFILE_PATH, next.path)
        }
        if (prev.sha256 != next.sha256) {
            appendNullableUtf8(fb, TlvTag.INPUT_PROFILE_SHA256, next.sha256)
        }
        if (prev.name != next.name) {
            appendNullableUtf8(fb, TlvTag.INPUT_PROFILE_NAME, next.name)
        }
        if (prev.cameraModel != next.cameraModel) {
            appendNullableUtf8(fb, TlvTag.INPUT_PROFILE_CAMERA_MODEL, next.cameraModel)
        }
        if (next.source == InputProfileTlvSource.DNG_EMBEDDED && (prev.source != InputProfileTlvSource.DNG_EMBEDDED || prev.dngIndex != next.dngIndex)) {
            fb.addU32(TlvTag.INPUT_PROFILE_DNG_INDEX, next.dngIndex.toLong())
        }
        if (prev.flags != next.flags) {
            fb.addU32(TlvTag.INPUT_PROFILE_FLAGS, next.flags)
        }
    }

    private fun encodeHslAll(hsl: FloatArray): ByteArray {
        require(hsl.size == 24) { "HSL array must have 24 elements" }
        val buf = ByteBuffer.allocate(96).order(ByteOrder.LITTLE_ENDIAN)
        for (v in hsl) buf.putFloat(v.canonicalZero())
        return buf.array()
    }

    fun encodeLocalMasksBlob(stack: LocalMaskStackSettings): ByteArray {
        val clean = stack.canonicalZeros()
        val out = ByteArrayOutputStream(256)
        val scratch = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
        fun u8(v: Int) = out.write(v and 0xFF)
        fun u32(v: Int) {
            scratch.clear(); scratch.putInt(v); out.write(scratch.array(), 0, 4)
        }
        fun f32(v: Float) {
            require(v.isFinite())
            scratch.clear(); scratch.putFloat(v.canonicalZero()); out.write(scratch.array(), 0, 4)
        }
        fun f64(v: Double) {
            require(v.isFinite())
            scratch.clear(); scratch.putDouble(v.canonicalZero()); out.write(scratch.array(), 0, 8)
        }
        fun label(s: String, maxBytes: Int) {
            val bytes = s.toByteArray(Charsets.UTF_8)
            require(bytes.size <= maxBytes) { "Label exceeds $maxBytes bytes" }
            u32(bytes.size)
            out.write(bytes)
        }

        u32(LOCAL_MASKS_BLOB_VERSION)
        u32(clean.layers.size)
        for (layer in clean.layers) {
            label(layer.id, LocalMaskConstants.MAX_ID_BYTES)
            label(layer.name, LocalMaskConstants.MAX_NAME_BYTES)
            u8((if (layer.enabled) 0x01 else 0) or (if (layer.inverted) 0x02 else 0))
            f32(layer.amount)
            u32(layer.components.size)
            for (comp in layer.components) {
                label(comp.id, LocalMaskConstants.MAX_ID_BYTES)
                u32(comp.kind.tlvCode)
                u32(comp.op.tlvCode)
                u8((if (comp.enabled) 0x01 else 0) or (if (comp.inverted) 0x02 else 0))
                f32(comp.opacity)
                when (comp.kind) {
                    MaskComponentKind.LINEAR_GRADIENT -> {
                        f32(comp.linear.start.x)
                        f32(comp.linear.start.y)
                        f32(comp.linear.end.x)
                        f32(comp.linear.end.y)
                        f32(comp.linear.feather)
                    }
                    MaskComponentKind.RADIAL_GRADIENT -> {
                        f32(comp.radial.center.x)
                        f32(comp.radial.center.y)
                        f32(comp.radial.radiusX)
                        f32(comp.radial.radiusY)
                        f32(comp.radial.rotationDeg)
                        f32(comp.radial.feather)
                        f32(comp.radial.midpoint)
                    }
                    MaskComponentKind.BRUSH -> {
                        u32(comp.brush.strokes.size)
                        for (stroke in comp.brush.strokes) {
                            f32(stroke.radius)
                            f32(stroke.feather)
                            f32(stroke.flow)
                            f32(stroke.density)
                            u8((if (stroke.autoMask) 0x01 else 0) or (if (stroke.erase) 0x02 else 0))
                            u32(stroke.points.size)
                            for (pt in stroke.points) {
                                f32(pt.x)
                                f32(pt.y)
                            }
                        }
                    }
                    MaskComponentKind.LUMINANCE_RANGE -> {
                        f32(comp.luminanceRange.low)
                        f32(comp.luminanceRange.high)
                        f32(comp.luminanceRange.lowFeather)
                        f32(comp.luminanceRange.highFeather)
                    }
                    MaskComponentKind.COLOR_RANGE -> {
                        f32(comp.colorRange.srcHue)
                        f32(comp.colorRange.srcSaturation)
                        f32(comp.colorRange.srcLuminance)
                        f32(comp.colorRange.range)
                        f32(comp.colorRange.hueRange)
                        f32(comp.colorRange.satRange)
                        f32(comp.colorRange.lumRange)
                    }
                    MaskComponentKind.LOW_SAT_PROTECT -> {
                        f32(comp.lowSatProtect.threshold)
                        f32(comp.lowSatProtect.feather)
                        f32(comp.lowSatProtect.strength)
                    }
                    MaskComponentKind.RASTER -> with(requireNotNull(comp.raster)) { u32(width); u32(height); f32(feather); rect.edges.forEach { f32(it.toFloat()) }; label(source.orEmpty(), com.rawlab.android.settings.RasterMask.MAX_SOURCE_BYTES); label(data, data.length) }
                }
            }
            val adj = layer.adjustments
            f32(adj.exposureEv)
            f32(adj.contrast)
            f32(adj.highlights)
            f32(adj.shadows)
            f32(adj.blackPoint)
            f32(adj.whitePoint)
            f32(adj.temperature)
            f32(adj.tint)
            f32(adj.saturation)
            f32(adj.hueShift)
            f32(adj.texture)
            f32(adj.clarity)
            f32(adj.dehaze)
            f32(adj.sharpening)
            f32(adj.denoise)
            u32(adj.toneCurve.mode.nativeValue)
            val curvePts = adj.toneCurve.cleanPoints
            u32(curvePts.size)
            for (pt in curvePts) {
                f64(pt.x)
                f64(pt.y)
            }
        }
        return out.toByteArray()
    }

    fun encodeSpotHealBlob(spotHeal: SpotHealSettings): ByteArray {
        val clean = spotHeal.canonicalZeros()
        val out = ByteArrayOutputStream(128)
        val scratch = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
        fun u8(v: Int) = out.write(v and 0xFF)
        fun u32(v: Int) {
            scratch.clear(); scratch.putInt(v); out.write(scratch.array(), 0, 4)
        }
        fun f32(v: Float) {
            require(v.isFinite())
            scratch.clear(); scratch.putFloat(v.canonicalZero()); out.write(scratch.array(), 0, 4)
        }
        fun label(s: String, maxBytes: Int) {
            val bytes = s.toByteArray(Charsets.UTF_8)
            require(bytes.size <= maxBytes) { "Label exceeds $maxBytes bytes" }
            u32(bytes.size)
            out.write(bytes)
        }

        u32(SPOT_HEAL_BLOB_VERSION)
        u32(clean.items.size)
        for (item in clean.items) {
            label(item.id, LocalMaskConstants.MAX_ID_BYTES)
            u8(item.mode.tlvCode)
            u8(item.shape.tlvCode)
            u8(item.sourceMode.tlvCode)
            u8(if (item.enabled) 1 else 0)
            f32(item.radius)
            f32(item.feather)
            f32(item.opacity)
            f32(item.target.x)
            f32(item.target.y)
            if (item.sourceMode == SpotHealSourceMode.MANUAL && item.source != null) {
                f32(item.source.x)
                f32(item.source.y)
            } else {
                f32(0.5f)
                f32(0.5f)
            }
            if (item.shape == SpotHealShape.STROKE) {
                u32(item.points.size)
                for (pt in item.points) {
                    f32(pt.x)
                    f32(pt.y)
                }
            } else {
                u32(0)
            }
        }
        return out.toByteArray()
    }
}

internal class ParamsSessionShadow {
    private var committed: ParamsCanonicalState? = null

    @Synchronized
    fun snapshot(): ParamsCanonicalState? = committed

    @Synchronized
    fun reset() {
        committed = null
    }

    @Synchronized
    fun apply(
        next: ParamsCanonicalState,
        interactive: Boolean,
        applyJson: () -> Unit,
        applyBinary: (ByteArray) -> Unit,
    ) {
        val current = committed
        if (!interactive || current == null || current.mode != next.mode) {
            applyJson()
            committed = next
            return
        }
        val patch = ParamsBinaryTlv.encodeIncrementalPatch(current, next)
        if (patch == null) {
            return
        }
        applyBinary(patch)
        committed = next
    }
}

internal object ParamsBinarySessions {
    private val sessions = ConcurrentHashMap<Long, ParamsSessionShadow>()

    fun shadowFor(handle: Long): ParamsSessionShadow =
        sessions.computeIfAbsent(handle) { ParamsSessionShadow() }

    fun release(handle: Long) {
        sessions.remove(handle)
    }
}
