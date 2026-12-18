# Photo Rendering Contract

## RAW Input

Normal X3F rendering is a separate display-referred input path. Its saved
rendering baseline, supported camera/settings combinations and legacy compatibility
are defined by the [X3F rendering contract](x3f-rendering.md). The scene-linear RAW
rules below continue to apply to ordinary RAW and legacy X3F.

The C API session and CLI keep their scene-mode default for compatibility. New
photo settings in all four native clients instead select `preview` (embedded
preview matching); a full/input-group reset also selects `preview`. Restoring a
saved exposure mode never replaces it with the new default. Older saved records
without an exposure-mode field retain `scene`, preserving their previous pixels.
Previously unedited photos open with neutral adjustments and no film or master
recipe selected in all four clients. Reopening an edited photo restores its saved
adjustments and look.
The scene-mode 0 EV baseline described below applies when that mode is selected.

LibRaw performs black subtraction, active-area crop, white balance, demosaic and highlight blending in camera channels. WB must precede demosaic: the earlier no-auto-scale path produced a measurable difference from LibRaw's normal WB-before-demosaic processing. Histogram auto-bright, content-dependent maximum adjustment and integer output-color conversion remain disabled. `highlight=2` retains maximum-normalized WB before 16-bit demosaic and blends clipped highlight chroma after demosaic, before our camera matrix and LUT. The former `highlight=1` unclip mode preserved false magenta in saturated DSC06251 car-body highlights. Blending is not darktable's opposed-chroma reconstruction and cannot recover lost sensor detail; bright colors can become less saturated. We recover green-normalized camera RGB as `image16 / (65535 * post_scale_pre_mul[1])`, then apply the camera-to-sRGB matrix in float. Matrix negatives and values above 1 survive; we do not globally clamp scene RGB to 1. This is not an all-float demosaic: quantization and LibRaw's treatment of sensor-overrange values remain. The raw source is never written.

Processing version 1 preserves LibRaw's released default interpolation choice
(AHD for ordinary three-color Bayer); versions 2 and 3 select VNG; version 4
blends LibRaw's own AAHD (`user_qual = 12`) and VNG per pixel by the photo's
noise (see [Dual Demosaic](#dual-demosaic-processing-version-4)). New C sessions and
public `RAWProcessOptions` retain version-1 behavior. Mac, Windows, iOS and Android new edits
explicitly select version 3, while records missing processing identity select
version 1. The additive `sony2fuji_session_set_processing_version` selects the
whole RAW/denoise/tone profile without changing request v2. Version 3 retains v2
demosaic and C5 while changing the SDR basic controls. Version 4 is version 3
with the AAHD/VNG dual demosaic for ordinary three-color Bayer, front-end capture sharpening for
Bayer and X-Trans (see [Capture Sharpening](#capture-sharpening-processing-version-4)), and
perceptual scene-side gamut compression (`OkLCh_LMSReg`) inside the neutral display transform
(ADR-2026-12-11). It is unreleased: its highlight handling
changes before release, clients neither create nor migrate to it yet, and its
pixels may change until the client switch, so it is not a compatibility baseline.
C++ callers may also select
`RAWProcessOptions::bayerDemosaic = BayerDemosaicMethod::DHT` as an explicit
alternative, or `BayerDemosaicMethod::AAHD` for plain AAHD without the VNG blend;
these are not automatic fallbacks or extra denoise stages.
Desktop clients expose a processing-version choice, not a separate demosaic selector.
Non-Bayer inputs, including X-Trans, four-color CFA, LinearRaw and Foveon, retain
LibRaw's original interpolation under every processing version, version 4 included. Fuji
SuperCCD (`fuji_width`, a 45-degree sensor layout) is an exception for AAHD and the
dual demosaic: LibRaw's own default avoids the AHD family there and no SuperCCD sample
validates it, so version 4 keeps VNG on those sensors, like version 3. The
quality parameter is reset on every process call, including decoder
reuse and white-balance reload. With FBDD off, interactive half-size processing
still bypasses full demosaic; enabling FBDD still forces full-size processing.
VNG reduces directional color structure in the evaluated high-ISO Bayer scene but
can increase false color on fine patterns; it is not a universal quality claim.
Ordinary edits and resets do not upgrade old records. The
[processing-version compatibility contract](processing-version.md) defines the
released baseline, strict rejection and explicit conversion semantics.

### Dual Demosaic (processing version 4)

On ordinary three-color Bayer (not SuperCCD), version 4 interpolates twice, with
LibRaw's VNG and AAHD, and blends the two results per pixel in camera space:
`out = VNG + w * (AAHD - VNG)`, rounded to 16 bits. AAHD chooses a horizontal or
vertical direction per pixel; in flat high-ISO areas those choices leave worm-like,
axis-aligned chroma texture that VNG does not show. Flat noisy areas therefore take
VNG and texture and edges keep AAHD's detail. The weight `w` is prototype candidate
C4 (chosen by eye on 2026-12-12) and is computed from the VNG result alone:
- `Y` is the BT.709 luminance of the VNG result in the working units of this
  section (rgb_cam x `1 / (65535 * post_scale_pre_mul[1])`), each sRGB channel
  clamped at 0 first.
- `varY(L) = a * max(L, 0) + b` is fitted on the VNG result with the shared
  flat-tile noise model (the tile selection of C5 and capture sharpening).
- `Ys = G1(Y)`; with central differences `gx`, `gy`:
  `r = (gx^2 + gy^2) / (kPixel * varY(Ys))`, capped at 16; `M = G2(r)`;
  `z = sqrt(M / kWindow)`; `w0 = smoothstep((z - 1.5) / 1.5)`;
  `w = G1(w0)` clamped to [0, 1] (values within 1e-6 of 0 or 1 snap to the end;
  the 16-bit result is the same). `G_sigma` is a Gaussian truncated at
  `round(4 sigma)` with reflect-101 borders. `kPixel` and `kWindow` are the medians
  of the uncapped `r` and of `M` over the fitted flat tiles, so `z` is about 1 in
  flat noise. Capping before the window keeps the weight of a strong edge within
  about 9 px (7–9 px measured for steps of 30x to 30000x the noise) whatever its
  contrast, so lights do not get a ring of AAHD texture.
- When the noise model is a constant fallback (fewer than eight flat tiles) or the
  image has no full 64x64 tile, `w = 1` and the output is plain AAHD. This departs
  from the prototype's declared fallback (calibrating on the quietest tenth of the
  tiles), which treated texture itself as noise when no flat area exists: on the
  quality gate it raised `fine_lines` demosaic error from 0.011 to 0.80 and the
  zone plate from 0.037 to 0.24. No prototype photo used the fallback.

Order: inside LibRaw's `dcraw_process`, at the Bayer interpolation step (after
black subtraction, white balance, FBDD when enabled and `pre_interpolate`). A
RawLab subclass of LibRaw installs LibRaw 0.22's `interpolate_bayer_cb` for version 4
decodes only and calls the RawLab-patched parallel `vng_interpolate()` and
`aahd_interpolate()`; LibRaw is not patched for this. It reproduces
`dcraw_process`'s dispatch for `user_qual = 12` (more than three colors or a bad
Bayer layout still go to VNG). `highlight=2` blending, the exposure anchor, the
camera matrix, lens correction, capture sharpening, AI correction and all later
stages run unchanged on the blended image. With an active AI Bayer replacement the
blend runs on the replaced mosaic and measures that mosaic's noise.

Consistency: the noise parameters `(a, b, kPixel, kWindow)` are fixed once per photo
and dcraw request (white-balance mode, user multipliers, FBDD level) from the
full-frame VNG result, cached on the `RAWProcessor` and dropped on load or
re-unpack; AI replacement mosaics are not cached. Each weight depends on VNG
luminance within 17 px, and the blend runs in 256-row bands with a 17-row halo.
The highlight ROI reference path (LibRaw `cropbox` windows with a 32 px margin)
reuses the photo's parameters; when none exist yet it first runs one whole-photo
VNG pass to estimate them. The noise parameters and the weights are therefore
bit-identical between full-frame decodes, ROI windows, band heights and worker
counts. The AAHD component keeps AAHD's existing per-window behaviour: its clamp
uses the channel minimum and maximum of the decoded window (see the Parallel AAHD
section of `third_party/libraw/README.md`), so a cropbox window can differ from the
full frame where that clamp binds; the dual demosaic adds no window dependence of
its own. Today only `applyCameraAIHighlightProtectionROI` decodes version 4 in
windows; camera HDR uses the version 1 demosaic and never reaches it. Capture sharpening keeps its own noise
fit, measured on the blended image it sharpens (and on X-Trans, which has no blend).

Cost and safety: one extra image copy (8 bytes per pixel) for the duration of the
two interpolations plus four float planes of one band; the ROI and camera-HDR
admissions count the copy. Cancellation is honoured during both interpolations and
before each blend band; a cancelled decode releases the image, so no half-blended
buffer survives. The stage is CPU-only in every GPU mode. Like capture sharpening it
uses the shared noise model's pure C++ tile operations and needs no OpenCV, so it
runs in builds without `SONY2FUJI_ENABLE_WAVELET_DENOISE` with the same pixels.

Scope: X-Trans, four-color CFA, LinearRaw, Foveon, SuperCCD and the half-size proxy
(which has no interpolation) keep their previous pixels; versions 1–3 are
unchanged. The quality gate (`raw_frontend_quality`) bounds version 4's maze
metric, the chroma axis anisotropy on flat ISO 6400 bands, at 1.10x version 3.
Blending two demosaics by a local detail measure also appears elsewhere (for
example RawTherapee's dual demosaic); this weight is RawLab's own noise-normalized
design and uses no third-party code.

### Capture Sharpening (processing version 4)

See also [camera-input-profile.md](camera-input-profile.md) for processing version 4 scene-linear DCP camera input calibration (`edits.input_profile`, schema v25), which replaces the embedded `rgb_cam` matrix while remaining orthogonal to `.rlook` display looks.

Processing version 4 adds a capture-sharpening stage to the RAW front end, shown
to users as "RAW detail" (RAW 细节优化). It is on by default for version 4 and can
be turned off per photo with the recipe root field `raw_detail: "off"` (schema 23;
the RFB1 tag `0x000B` carries the same choice). An absent field means on. Versions
1–3 reject the field and never sharpen, so their pixels are unchanged. It is a
property of the decode, not a creative adjustment: the `edits.detail.sharpening`
slider keeps its meaning and its default of 0, and output sharpening is separate.

Order: after LibRaw's demosaic and `highlight=2` blending, and after the exposure
anchor (scene baseline or embedded-preview match) has been measured, so the anchor
does not depend on the toggle; before the camera matrix, lens geometry, TCA and
vignetting sampling, any AI correction, user exposure, C5 and all later stages. It
works in sensor orientation on LibRaw's 16-bit, white-balanced camera RGB.

Method (clean-room implementation of Richardson, "Bayesian-Based Iterative Method
of Image Restoration", JOSA 62:55–59, 1972, and Lucy, "An iterative technique for
the rectification of observed distributions", AJ 79:745–754, 1974):
- `Y` is the linear working-space luminance, the BT.709 row of (camera matrix x
  output scale) applied to the camera channels.
- Three Richardson–Lucy iterations with a Gaussian PSF of sigma 0.8 px:
  `u <- u * G(Y / max(G(u), 1e-6))`, starting from `u = Y`.
- A detail mask `smoothstep(2, 4, |grad(G1 * Y)| / (r0 * sigma_n(Y)))`, blurred
  with a sigma 1 Gaussian. `r0` is the gradient operator's response to unit white
  noise; `sigma_n(Y) = sqrt(aY * Y + bY)` comes from a luminance noise fit on the
  same sparse flat 64x64 tiles C5 selects (shared `noise_model` rules). With fewer
  than eight flat tiles the fit falls back to the constant variance of the quietest
  tenth of the tiles; images without one full tile are left unchanged. The rules
  are plain C++ in every build; the stage computes the tiles' sigma 3 Gaussian
  (25 taps, mirrored border) and the periodic-pattern spectrum with its own C++
  blur and radix-2 FFT, so version 4 does not depend on the optional
  `SONY2FUJI_ENABLE_WAVELET_DENOISE` / OpenCV build. C5 keeps OpenCV's blur and
  DFT for the same rules, so C5 output is unchanged.
- The sharpened luminance is clamped to the 3x3 range of the input luminance
  (no overshoot beyond local extremes), and every camera channel of the pixel is
  scaled by `Y'/Y` (rounded and clamped to the 16-bit range). Chroma ratios
  therefore do not change, except where `Y'/Y > 1` meets a channel that is already
  at or near 65535 after white balance: that channel is clamped while the others
  grow, so such near-clipped pixels can shift slightly in hue (most of them sit in
  the clipped-highlight guard below).
- Clipped highlights follow true sensor saturation. A pixel is marked when any
  raw CFA sample in its 3x3 neighbourhood (`rawdata.raw_image` at
  `(row + top_margin, col + left_margin)`, before black subtraction and white
  balance) is at or above `maximum - 0.005 * (maximum - black)`, compared exactly
  in integers. `maximum` is `rawdata.color.maximum`, the white level LibRaw scales
  to full range (`adjust_maximum_thr = 0`, so it is not lowered from the data).
  `black` is the level LibRaw subtracts from that sample: `rawdata.color.black +
  cblack[c] + cblack[6 + (row % cblack[4]) * cblack[5] + col % cblack[5]]` (the
  last term only when `cblack[4]` and `cblack[5]` are set), where `c` is the
  sample's CFA color from the unpack-time layout `rawdata.iparams` (`filters`,
  or `xtrans` for X-Trans; `dcraw_process` later rewrites `idata.filters`).
  The 0.5% margin covers formats that store saturation just below `maximum`:
  Sony lossy-compressed ARW decodes it to curve code 16372, and with black 512 the
  14-bit threshold is about 16304. Any 3x3 window of a Bayer or X-Trans mosaic holds all
  three colors, and demosaicing the pixel reads at least those samples. A CFA
  file has this single white level: DNG `WhiteLevel` is already folded into it,
  per-channel `dng_whitelevel` applies only to LinearRaw, and `linear_max` is a
  highlight linearity limit (Sony 15360 below the 16383 white; Nikon derives it as
  `maximum / 1.07`), not a saturation point. Marked pixels and every pixel within
  3 px of them (`dx^2 + dy^2 <= 9`) are left bit-identical; the mask is feathered
  with a sigma 1 Gaussian outside that ring. Bright colors that only exceed
  LibRaw's highlight-blend threshold (any channel above `65535 * min(pre_mul)`,
  for example a bright sky whose red or blue channel passes the green saturation
  level) are sharpened. Known limit: a camera whose channel saturates further below
  `maximum` than the margin is not marked there (local sample: Canon EOS R7 at
  ISO 100, red at 16283, 0.63% below the 16383 white); a per-file plateau detector
  is shared future work with highlight reconstruction. The 3x3 range clamp still
  prevents overshoot at such edges.

Scope: full-size decodes of ordinary three-color Bayer and X-Trans. The stage is
skipped for the half-size interactive white-balance proxy (the exact decode after
release is sharpened); "half size" means what LibRaw actually decodes, so a
half-size request with FBDD noise reduction, which LibRaw decodes at full size, is
sharpened. It is skipped whenever AI denoise is on, on either route (Bayer
replacement or scene RGB) and at every strength including 0: the AI output is the
detail stage, and the AI result caches are not keyed by `raw_detail`.
`Pipeline::captureSharpeningActive()` (version 4, `raw_detail` on, AI off) is the
single predicate for the decode options of AI preparation and of rendering and for
the full-decode cache key, so switching `raw_detail` between preparation and
rendering cannot pair an AI result with a differently sharpened decode; the AI
scene-RGB input decode also clears the flag itself. With AI on at strength 0 the
photo shows the unsharpened version 4 decode, not the `raw_detail` result; turning
AI off restores capture sharpening. `RAWProcessor` applies the same rule to any
`bayerOverride`, whatever its blend. Fixed D65 camera-HDR profiles (`hdrCameraProfile`)
use their `balancedToSrgb` matrix for the capture-sharpening luminance calculation.
The stage is skipped for Fuji SuperCCD, four-color CFA, LinearRaw, Foveon/X3F and
non-square pixels.

The stage is CPU-only in every GPU mode; Auto and Force are unaffected and Force
does not reject it. It processes row bands of up to 256 rows (chosen so five float
planes take about 40 MB) with `max(32, 2 * iterations * ceil(3 * sigma), 7)` halo
rows on each side, 32 for the defaults and 240 at the parameter limits (sigma 4,
10 iterations); band size and thread count do not change pixels. Working memory is
five float planes of (band + 2 x halo) rows, `halo` rows of saved luminance, a
dilation buffer of (band + 2 x halo + 2r) rows x (r + 1) bytes per pixel column
when the photo has clipped pixels (r = 3), and the caller's 1-bit clip bitmap of
the whole image; for a 61 MP frame that is about 42 + 1 + 9 + 7.5 MB, roughly
60 MB. Cancellation is honoured until the first band is written; after that the
stage completes and then reports the cancellation, so callers never see a
half-sharpened image. The toggle is part of the full-decode RAW cache key but not
of the preview-exposure anchor key, so both variants share one anchor estimate and
C5 analyses separate automatically. The generated quality gate
(`raw_frontend_quality`, front end `v4_detail`) locks these limits: MTF50 gain of
at least 15% on the 0.5 px and 0.35 px slanted edges, overshoot and undershoot of
at most 5%, and at most 10% more flat-area luma noise at ISO 6400; it also holds the
current MTF50 gains and the noisy-edge overshoot within 3% of their recorded values
as regressions. Measured on the current build: MTF50 gains of about 41% and 34%,
overshoot of at most 0.02%, flat-area luma noise +0.6…+0.8%, and a noisy-edge
overshoot of 7.6% (version 4 without the stage: 2.6%).

Default 0 EV is a declared scene-development baseline: **+0.7 EV plus valid DNG BaselineExposure**. The +0.7 is a workflow starting point, inspired by darktable's scene defaults, NOT sensor calibration or a claim that every camera needs this exact offset. DNG metadata is applied once (DJI fixture: +0.35, total +1.05 EV; Sony without that tag: +0.7 EV). Missing/sentinel/non-finite/out-of-range metadata falls back to zero metadata offset. User +1 EV still doubles the linear input. The default never decodes or meters the embedded JPEG. We deliberately do not undo a photographer's EXIF ExposureBiasValue, and do not invent undocumented camera-specific dynamic-range compensation.

Optional `preview` mode retains the earlier median matching approximation: it samples 128x128 luminance values and applies `preview_median / raw_median` instead of the scene baseline, not on top of it. Preview styles, profiles, cropping and black borders can bias it. Untagged previews assume sRGB; known non-sRGB DNG previews are skipped, gray gamma 2.2 is handled explicitly. Missing/invalid references fall back to the scene baseline. Sensor mode applies neither metadata nor the workflow boost. In C++, disable both `applyBaselineExposure` and `matchEmbeddedPreviewExposure` for sensor mode. The C ABI exposes `sony2fuji_session_set_raw_exposure_mode` without changing the v2 request layout; the mode is part of the RAW cache key. Custom white balance and AI renders reuse the as-shot preview match measured at the current FBDD level (switching FBDD under custom white balance runs an extra full-size camera-WB decode to re-estimate the anchor), so a session that went through other white-balance or FBDD settings renders the same pixels as a fresh one. Mac exposes all three modes and the actual base offset. Sensor saturation is not recoverable, and film LUTs may deliberately change apparent brightness.

`RAWProcessor` returns float working data. `outputBitsPerSample=8/16` only quantizes the non-linear display path; the linear path always retains float precision. The legacy `getNativeColorSpace()` name returns the last processed working space. Unspecified camera-native matrix transforms now fail instead of substituting sRGB primaries.

Embedded camera color data is selected independently of white-balance mode
(`use_camera_matrix=3`). Changing from camera WB to Kelvin/tint must not also
switch from an embedded matrix to LibRaw's fallback matrix. Unpack error counts
are fatal even when LibRaw returns success, so damaged decoder output cannot be
exported as a valid image. Preview exposure retains its 64-million-pixel decode
limit and uses a smaller embedded thumbnail when the default preview exceeds it.

Source dependency builds apply `cmake/patch-libraw.cmake` to LibRaw 0.22.2.
For non-DNG Sony RAW, a complete, in-bounds `DefaultCropOrigin/DefaultCropSize`
on the selected RAW IFD defines the active image area. Sony's private aspect-ratio
crop tags must not replace it: in-camera 4:3, 16:9 or 1:1 framing must not discard
pixels from that active area. Missing or invalid standard crop metadata retains
the existing LibRaw fallback. New edits use the complete active area for both
SDR and camera RAW HDR. Processing versions 1 and 2 keep the pre-change
LibRaw inset rectangle so saved normalized geometry continues to address the
same pixels. Preview, export and camera RAW HDR inspection use that same rectangle.
X-Trans demosaic tiles read an immutable source copy before parallel processing;
their output must never feed adjacent tiles' overlapping source halos. This
keeps OpenMP enabled but adds eight bytes per active sensor pixel during X-Trans
demosaic (about 304 MiB for a 40 MP image). Camera-specific corrections and their
sample-limited validation are documented in the RAW compatibility report.

JPEG XL DNG (compression 52546) uses the pinned Adobe DNG SDK 1.7.1 through
LibRaw, with a per-processor host whose lifetime exceeds LibRaw's. Only this
decoder receives the SDK host. `LIBRAW_RAWOPTIONS_DNG_STAGE2` runs Stage1
opcodes before linearization even when OpcodeList2/3 are absent.
these flags must be present during final LibRaw identification, not just
unpack, so SDK-linearized channels do not receive a second range-based WB
correction. The core first identifies the decoder without retained SDK flags,
then reopens only JXL with its Stage2 flags. Other formats keep their original
single-open identification and cannot inherit JXL state across reuse.
`LIBRAW_RAWOPTIONS_DNG_STAGE23_IFPRESENT_JPGJXL` also applies Stage3 when present.
`LIBRAW_RAWOPTIONS_DNG_ALLOWSIZECHANGE` lets LibRaw synchronize the SDK's
ActiveArea-cropped dimensions and clear the storage margins. The glue also
translates inset crop origins into the cropped image coordinates, avoiding
rejection, a second ActiveArea crop or a shifted DefaultCrop. Unsupported
required opcodes fail rather than being ignored.
LibRaw then develops the decoded camera channels using the existing exposure
and color pipeline. SDK memory exceptions retain their OutOfMemory category
through initial load, white-balance reload and the C ABI.
Other RAW/DNG formats retain their previous decoder paths. SDK and LibRaw must
share the same platform and `qDNGThreadSafe` definitions to preserve SDK class
layout, including on iOS/Android. XMP editing and the SDK validator are not
included. Synthetic lossless 16-bit LinearRaw fixtures compare JXL with the
same uncompressed pixels, including a Stage1-only required MapTable, a required
Stage2 GainMap with internal ActiveArea, orientation, WB reload and decoder
reuse. The SDK allocation-failure hook verifies the C ABI memory status.

### Display-Referred Raster Input

The additive `SONY2FUJI_INPUT_DISPLAY_BUFFER=2` consumes tightly packed opaque
RGB8/RGBA8 or little-endian RGBA16 display-sRGB. Existing `RAW=0`, scene `BUFFER=1`, request v2 layout and
their rendering are unchanged. The shared macOS/iOS ImageIO adapter applies EXIF orientation
once and converts tagged RGB to sRGB; untagged RGB assumes sRGB. It accepts
single-frame 8-bit SDR JPEG, PNG, TIFF and HEIF, plus opaque 16-bit integer RGB
PNG and TIFF, including RawLab's own PNG exports.
For Sigma Photo Pro TIFF exports with a separate 160-pixel preview IFD, it
decodes the full-resolution primary image only. An explicitly paginated IFD
is never treated as a preview.
PNG/TIFF 16-bit precision is retained as little-endian RGBA16 at the sRGB buffer
boundary and through float processing before output encoding. Nonopaque alpha
(including 65534 at 16 bits), high-bit-depth formats other than integer RGB
PNG/TIFF, floating-point/HDR, multi-frame/page and CMYK inputs are rejected.
Untagged grayscale/indexed images are not inferred to use
a particular gray transfer function and are rejected.

Raster import adapters on macOS and Windows accept up to 200,000,000 source
pixels, the shared core limit (`kMaxSourcePixels` in `include/sony2fuji/pixel_limits.h`)
that also bounds HDR, AI, X3F and ProRAW canvases. It covers 150 MP medium-format
files such as the Phase One IQ4; the CLI advertises it in `raster_input`.
iOS display-image decoding and Android's 8-bit Bitmap import keep 128,000,000
pixels for now (`kMaxMobileRasterPixels`, #933): they have no memory admission
before decoding, so an oversized image is more likely to get the app killed than
to fail cleanly. Mobile HDR paths admit memory first and follow `kMaxSourcePixels`.
Android integer PNG16 has a separate 32,000,000-pixel decode limit: its 8-byte
output plus decoder/orientation buffers would otherwise exceed 2 GB near 128 MP.
The check runs before pixel decoding and reports the PNG16-specific limit.
Overflow checks and format/depth validation still run before allocation. This
is a decode budget, not a promise that every device has enough free memory.
The separate embedded-preview exposure-reference budget does not limit RAW
main-image decoding.

Display input is inverse-sRGB-decoded once, uses the existing linear exposure,
wavelet, look, tone/HSL, chroma/detail/effects and geometry stages, and re-encodes
sRGB instead of adding the RAW scene sigmoid. With defaults its RGB8 pixels
round-trip exactly. It receives no RAW exposure baseline, as-shot WB or FBDD.
Native clients disable those camera-specific controls; mixed batch snapshots
resolve them independently for each input. Agent v4
uses explicit `input.type=raster`, `exposure.mode=sensor` and WB `none` and rejects
explicit RAW-only edits. A RAW film/DCP look applied to already rendered pixels
is a creative effect, not recovery of sensor latitude or a calibrated camera match.

Mobile JPEG/raster lens correction is opt-in. The additive
`sony2fuji_session_set_display_lens_metadata` setter accepts versioned
`sony2fuji_lens_metadata`, copies camera/lens strings, and clears all metadata
when passed null. `sony2fuji_session_inspect_lens_metadata` reports matching and
calibration availability without decoding RAW. The request-v2 layout is unchanged;
RAW sessions retain their own metadata and ignore this display-input metadata.
Callers that do not supply display metadata retain the previous unsupported-input
result for active lens correction.

The adapter passes structured EXIF camera/lens identity, focal length, aperture
and the original orientation (1–8). Pixels have already been oriented once.
Lens mapping uses the original sensor-axis dimensions and transforms sampling
coordinates into the oriented display buffer, without rotating the image again.
It runs after inverse sRGB and before exposure, effects and user geometry, with
the same metadata/configuration for preview, PNG/JPEG and rendered DNG export.
Distortion, TCA and automatic edge cropping use catalog calibration; profile
vignetting is not exposed as an implemented operation.

Correction is off by default because JPEG may already contain camera corrections.
A manual profile still requires valid focal length and camera crop factor, either
from a matched camera or explicit per-photo values. Missing/ambiguous calibration
must remain visible and cannot be reported as applied. Mobile edit records store
optional focal-length/crop-factor overrides; they are cleared when the source
changes and are not transferred as another photo's metadata. Cross-kind batch
adaptation clears lens settings. Desktop raster controls and the JSON agent
interface retain their existing capability restrictions until they provide this
metadata contract.

This display-referred path (`SONY2FUJI_INPUT_DISPLAY_BUFFER`) runs on CPU as
well as the Metal, GLES, and D3D11 photo GPU pipelines, switching from the RAW
neutral sigmoid to sRGB display transfer; Auto falls back to CPU on unsupported
stages or backend failure, and Force requires real platform GPU success. Normal
X3F remains CPU-only (returning UNSUPPORTED in Force). Rendered DNG output preserves the
result as output-referred 16-bit integer linear sRGB; it does not turn an 8-bit
source into RAW/HDR.
The Apple adapter uses ImageIO. Windows uses WIC for 8-bit JPEG and 8/16-bit
integer RGB PNG and classic TIFF, and its bundled libheif for opaque 8-bit SDR
HEIF. It converts tagged RGB to sRGB and treats untagged RGB as sRGB. BigTIFF
remains unsupported. The same Sigma Photo Pro exception applies on Windows only
to a 16-bit primary followed by one smaller 8-bit IFD with a 160-pixel long edge
and matching aspect ratio (within one primary-image pixel of cross-product
rounding). Neither IFD may carry a page marker (`PageNumber`, the
`NewSubfileType` page bit, or `OldSubfileType=3`). Windows converts high-bit-depth
pixels to 64bpp RGBA before ICC-to-sRGB conversion, preserving 16-bit channels.
Its bounded display-preview entry point always returns RGBA8, including when
the source needs no resizing. Windows decoding and ICC behavior require native
Windows verification rather than inference from Mac results.
Windows chooses JPEG/PNG/TIFF/HEIF validation from the file signature, so a misleading
supported extension does not select the wrong metadata parser. The four clients
share the SDR MPF validator. It accepts a primary JPEG with camera or OEM
auxiliary images (`0x010001`, `0x010002`, or `0x000000`, with or without an MP
Attribute IFD, parent/child/representative flags, or trailing data) and
rejects explicit MPF gain maps (`0x050000`), multi-stream primary/auxiliary XMP
or ISO 21496-1 gain maps (including Apple legacy HDR and UltraHDR v1 auxiliaries
tagged as `0x000000`), stereo/panorama/multi-angle images
(`0x020000..0x02ffff`), and structurally invalid, overlapping, or out-of-bounds
image ranges. Single-stream JPEGs whose secondary gain-map stream was stripped
after the primary `EOI` (such as social-app compressed SDR re-saves retaining
orphan `hdrgm:` / `GContainer` XMP) classify as `NOT_HDR` in HDR probing and
decode as ordinary SDR JPEGs across all four clients. Overlap and boundary checks
anchor Image 0 to the actual scanned primary JPEG EOI so stale MPF primary sizes
left behind by EXIF/XMP scrubbers (which shrink or grow APP1 before APP2 without
rewriting MPF) do not falsely reject valid TIFF-relative auxiliary images. Each
client decodes the primary JPEG at full resolution with its platform decoder.
Unknown non-sRGB PNG `cICP` metadata without a supported ICC profile is rejected
instead of guessed; legacy `gAMA`/`cHRM` chunks and `sRGB`/`cICP` coexisting
with a valid `iCCP` profile are accepted. On Apple, SDR PNG8/PNG16 `cICP`
`{1,13,0,1}` (sRGB), `{12,13,0,1}` (Display P3), and `{1,1,0,1}` (BT.709) are
accepted when ImageIO decodes the declared color space, then converted to sRGB.
This also applies when a matching ICC profile is present. The adapter verifies
the decoded space rather than assuming every OS version understands `cICP`.
Other combinations remain unsupported: ImageIO on macOS 27.0.1 ignores
`{1,6,0,1}` and returns sRGB with unchanged code values, so accepting it would
lose the declared transfer function. HDR `cICP` (including PQ/HLG),
mastering/content-light metadata (`mDCv`/`cLLi`), and malformed `cICP` lengths
remain rejected across all clients. Windows and Android accept `cICP`
`{1,13,0,1}` directly and accept `{12,13,0,1}` / `{1,1,0,1}` when accompanied by
a valid `iCCP` profile for color conversion.
Android uses a separate API-26-compatible platform decoder for validated 8-bit
JPEG/PNG files and accepts bounded `[0, 1]` SDR RGB color spaces (including
custom camera/monitor matrix-TRC ICC profiles) while rejecting HDR/extended
color spaces.
Opaque integer RGB/RGBA16 PNG uses the bundled PNG decoder to retain all 16 bits,
applies EXIF orientation once, and converts embedded ICC profiles (matrix/TRC,
sampled curves, and LUT transforms) to sRGB via native `lcms2`. Its owned native
RGBA16 buffer reaches the display-buffer C API without an 8-bit or half-float
intermediate; untagged RGB assumes sRGB. Actual transparency remains unsupported
at either depth.
After a primary JPEG's EOI (or PNG's `IEND`), Android ignores trailing data such
as Motion Photo video, SEFT, or camera trailers. Non-XMP/non-ICC JPEG APP
segments (including APP11 C2PA/JUMBF and vendor metadata) are ignored; HDR
gain-map rejection on JPEG requires a secondary JPEG stream after primary `EOI`
alongside APP1 XMP (`http://ns.adobe.com/xap/1.0/\0`) or APP2 ISO 21496-1 (and
remains enforced on PNG text chunks).
Android also supports validated SDR HEIF through the platform decoder on API 28+.
TIFF and the native file-loader entry point remain unsupported on Android.
The native clients resolve camera-only settings separately for every mixed-batch
target and retain the original frozen recipe. A raster source's dormant camera
WB, lens and exposure-baseline values do not become active on a RAW target:
the target uses its own as-shot WB and the client's default RAW exposure mode.
An active master recipe's tint remains a relative style offset against that
target WB, not a source-camera WB value to copy or discard.
Mobile Agent interfaces remain out
of scope. Desktop evidence and remaining ICC/physical-device limits are recorded
in `docs/archive/verification/windows/VERIFICATION-agent-v08.md`; mobile evidence is recorded in
the [PR #62 delivery record](https://github.com/dancancer/RawLab/pull/62).

## Rendering Order

The optional desktop DualDn experiment replaces the normalized Bayer input before
native demosaic and supplies an exposure-independent camera-space RGB correction.
It retains the current processing version's demosaic, native color conversion,
highlight handling and exposure anchoring. The correction is derived from the
difference between inverse-Rec.709 model output and its official ISP skip image;
it is zero in protected highlight regions and is applied only once, before the
existing lens/orientation/display path. Negative and super-white linear values
remain representable. DualDn's input adaptation (`scene_rgb_adapter.cpp`) retains the legacy
neutral display curve and skips AI denoising on out-of-gamut pixels (ADR-2026-12-11 Appendix #31).
AI bypasses FBDD, wavelet and display-chroma denoising;
sharpening and later edits keep their existing order. Full protocol and cache
identity rules are in [the DualDn contract](../../docs/architecture/dualdn-inline-denoise.md).


1. Decode RAW to linear RGB with the selected exposure baseline, or inverse-sRGB-decode an explicitly tagged raster buffer. Buffer inputs receive neither RAW metadata nor the +0.7 baseline.
2. Run optional linear-sRGB wavelet denoising, then apply relative white balance and `2^exposure_ev * brightness` in linear sRGB. Custom RAW WB multipliers are applied once, during decode.
   Processing v3 then applies its local highlight/shadow gain in scene-linear RGB, before the neutral or film look. It preserves channel ratios and super-white headroom; v1/v2 keep their display-domain tone stage. This versioned SDR path does not replace the separate HDR renderer.
   Camera calibration runs between exposure/WB and this gain. For RAW and linear buffer inputs the gain's smoothed analysis field is measured from the pixels after the matrix and exposure/WB but before camera calibration, on every path: export with or without geometry or wavelet, previews, the 1:1 viewport ROI, CPU and Metal/GLES/D3D11. Calibration changes the pixels the gain multiplies, not where it falls. Display-referred buffers measure the field after calibration on every path (CPU and Metal/GLES/D3D11).
3. Generate the neutral reference with a fixed log-logistic display curve, then sRGB encode. For positive x the linear display value is `1 / (1 + ((1-g)/g) * (g/x)^1.5)`, with `g=0.1845`; black is 0 and highlights approach 1 smoothly. Processing versions 1–3 apply this scalar curve per channel (`<= 0 -> 0`). Processing version 4 first applies target-gamut-parameterized perceptual constant-hue scene gamut compression (`OkLCh_LMSReg`, `th=0.90, p=1.5, u_min=0.93, t0=0.05`, bit-identical outside `r <= 0.90` for `min(rgb) >= 0`, C¹ continuous at `r = th` and across `Y = 0`) before the per-channel sigmoid curve, across every neutral display call site (neutral reference, Log-to-neutral LUT output, native contract LUT `RawLabNeutral` input / scene-referred output, GPU transaction path, and DCP neutral base). This independently implemented mathematical subset follows the same curve family as darktable sigmoid, but does not reproduce its primaries adjustment or full default pipeline.
4. For a film CUBE: start from the un-tonemapped, uncompressed scene-linear input, transform to its declared F-Gamut or F-Gamut C and encode F-Log, F-Log2 or F-Log2C (retaining contract domain clamps on F-Log encoding and CUBE coordinates, ADR-2026-12-11 Appendix #4–#5), then interpolate the CUBE. Named display outputs bypass the neutral curve (native contract LUT display-referred outputs retain their `[0, 1]` domain clamp, Appendix #10). Explicit Log outputs are decoded back to linear BT.709/sRGB, then rendered with the version-appropriate neutral display transform. A compiled DCP `.rlook` instead evaluates its preserved matrix/HSV/tone stages directly from uncompressed common linear sRGB (retaining DNG-SDK reference clamps on ProPhoto HSV/tone stages, Appendix #6–#8), without F-Log2, an RGB CUBE or an extra neutral curve, and maps its ProPhoto-to-sRGB output through `preEncodeGamutMap` (per-channel `[0, 1]` clip for sRGB, Appendix #9). Log encoding itself never normalizes exposure, and there is no linear clamp at 1 before it.
5. Blend neutral and film outputs in the same display-encoded RGB convention. Strength 0 is continuous with the no-LUT rendering. Optional Dehaze precedes black/white endpoint controls and the tone/curve/contrast/saturation sequence. The curve slot selects either the unchanged legacy S scalar or the custom PCHIP curve (`lutools/docs/tone-curve-v1.md` in git history `079a60a7b`), with custom identity bypassing all arithmetic; optional vibrance follows it, then HSL, color grading, optional display-chroma and legacy detail denoising, Clarity, sharpening, vignette and grain, optional geometry, and final resizing. Each new zero control bypasses arithmetic and clamping exactly. Versioned formulas and quality admission are in tone controls v1 (`lutools/docs/tone-controls-v1.md` in git history `079a60a7b`) and atmosphere v1 (`lutools/docs/atmosphere-v1.md` in git history `079a60a7b`). Active Clarity/Dehaze uses CPU; FINAL/export and previews without viewport reduction use the complete source. Viewport PREVIEW+BUFFER may compute on a reduced source with the full-source analysis scale, as described below. GPU Auto falls back for the whole path and Force returns unsupported. CPU parallel execution preserves output bytes for the same input and preview policy at any thread count.

Processing v3 substitutes the contrast, black/white, vibrance, Clarity and Dehaze
formulas described in basic controls v3 (`lutools/docs/basic-controls-v3.md` in git history `079a60a7b`). Active v3
highlight/shadow processing follows the same full-source/viewport policy as
Clarity/Dehaze. Active v3 tone controls use CPU with Auto fallback and Force
unsupported; neutral, exposure-only and saturation-only requests retain their
existing GPU admission. Legacy versions preserve their previous formulas.

Geometry uses the oriented, lens-processed source: clockwise quarter turns,
flips in that canvas, centered horizontal/vertical perspective, centered inscribed
straightening, then normalized crop. Perspective and straightening share one
bilinear sampling pass; zero perspective preserves basic geometry exactly.
It bypasses interactive half-size proxies and the default early resize while active;
PREVIEW+BUFFER viewport opt-in may instead use a reduced source as described below.
FINAL and file output retain the full source. Integer geometry
copies pixels; straightening samples once with bilinear edge extension, without
clipping linear values. Identity preserves existing rendering. The common CPU
geometry stage also finishes GPU Auto output; Force with active geometry returns
unsupported. Units, canvas rounding and API lifecycle are in [Edit JSON](edit-json.md#geometry-in-recipe-v2).
6. Write RGB/RGBA preview, JPEG, actual 16-bit PNG, or rendered DNG. PNG includes an sRGB chunk. Photo outputs use an sRGB display interpretation; the film-simulation names alone do not establish camera-to-camera colorimetric equivalence or a measured display EOTF. JPEG consumers must use this sRGB interpretation.

### Rendered DNG

`SONY2FUJI_OUTPUT_DNG=4` is an additive FILE-only format; request v2 layout and
existing format values are unchanged. It consumes the same FINAL display-sRGB
float RGB after LUT/recipe strength, WB/exposure, tone, HSL, denoising, detail,
effects and final resize. It never serializes interactive proxies or scene RAW.

The encoder rejects nonfinite values, clips SDR channels to [0,1] like PNG, and
inverse-sRGB-decodes them before quantizing to 16-bit unsigned RGB. DNG 1.4 LinearRaw stores this
output-referred image (`ColorimetricReference=1`) under a virtual linear-sRGB
camera, Bradford D65-to-D50 ColorMatrix/ForwardMatrix, D50 white, zero baseline,
identity tone curve and DefaultBlackRender None. Neutral Adobe XMP disables
initial tone, sharpening, noise reduction and effects. The already oriented
pixels have orientation 1. No original sensor pixels, capture EXIF, old preview,
MakerNotes or source camera calibration is copied into this virtual profile.

The first TIFF directory contains a 160-pixel-long-edge sRGB JPEG thumbnail and
references both the 16-bit LinearRaw image and a full-size sRGB JPEG preview as
subdirectories. Previews use the final display-sRGB pixels, are lossy 8-bit JPEGs,
and increase the file size; they do not alter the 16-bit image. If a dimension
exceeds JPEG's supported limit, the full preview is reduced proportionally.
Viewers can choose either a preview or their own rendering of the LinearRaw image.

The preserved result is appearance, not original RAW latitude or separately
reversible RawLab controls. Lightroom import presets or later edits can change
the appearance. Serialization uses libtiff, with an uncompressed three-channel
16-bit integer image and no ExtraSamples. Quantization occurs in linear sRGB,
without a JPEG/PNG intermediate, and differs from the float result by at most
half a 16-bit linear step per channel. Other RAW readers can apply their own
tone, highlight or gamut mapping and ignore Adobe-specific XMP, so their display
may differ from the baked appearance, particularly for saturated colors.

DNG writes stage in the destination directory and atomically replace the target
only after a successful flush. Failed writes preserve existing output files.
Classic TIFF size is preflighted below 4 GiB; BigTIFF is not emitted. The additive
`SONY2FUJI_STATUS_OUTPUT_IO_ERROR=6` distinguishes output storage failures from
source `IO_ERROR=3`, without renumbering existing statuses or changing requests.

In exact/default rendering, sharpening and legacy noise reduction skip the early preview downsample on CPU, Metal, GLES and D3D11. These fixed pixel-radius filters run at source resolution before the final preview resize, matching their export footprint. The separately opted-in viewport approximation below filters the reduced input instead. When both are zero the existing fast preview path remains unchanged. Mac's contrast/saturation controls use percent offsets from the core's identity value 1; highlight signs are reversed at the UI boundary so positive values consistently brighten. All six output adjustments default to an identity result.

The film output interpretation is a declared application convention. It is not a claim that Fujifilm's short LUT overview specifies every viewing parameter. No guessed extra gamma is applied to an already rendered film LUT output.

### HSL Mixer

`sony2fuji_session_set_hsl` takes a versioned 104-byte configuration without
changing request v2. Hue, saturation and lightness each have eight values in
red/orange/yellow/green/aqua/blue/purple/magenta order, all in [-100,100]. Clients
set the complete configuration on every render and freeze it in batch snapshots.
Invalid/nonfinite values leave the session's previous configuration intact.

HSL runs on display-encoded sRGB, after existing tone/color adjustments and
before chroma denoising, detail and effects. Circular hue centers are
0/30/60/120/180/240/270/300 degrees. Smoothstep interpolation mixes the adjacent
channels. Hue shifts by 0.3 degrees per control unit, saturation multiplies by
`1 + value/100`, and lightness applies the black/white-anchored proportional odds
curve `(L * g) / (L * (g - 1) + 1)` with `g = 2^(dl / 50)`; saturation/lightness
clamp to [0,1]. Achromatic pixels remain unchanged. A zero configuration is an
exact bypass. These controls are an application convention, not a Lightroom match.
Hue-dependent lightness `dl` is weighted by a smooth chroma mask
`smoothstep(0, 0.20, baseChroma)` where
`baseChroma = (1 - |2 * L - 1|) * clamp(S, 0, 1)`. Hue is ill-conditioned near
gray and across low-chroma bokeh or shadow transitions; ramping lightness over
`baseChroma` in `[0, 0.20]` and pinning black/white endpoints prevents low-saturation
brightness speckles, contour tearing and endpoint clipping while reaching full
strength at or above `baseChroma = 0.20`. This chroma mask and proportional curve
are shared by CPU and all three GPU backends and leave hue/saturation controls
unchanged.
Tone and contrast may leave finite working RGB outside [0,1]. For those pixels,
HSL applies only the change from its clamped neutral reconstruction and adds
that change to the original RGB. Thus an arbitrarily small interpolated control
does not suddenly clamp an otherwise untouched hue. CPU and all GPU backends
preserve this out-of-range residual. Under `ProcessingVersion::FrontEndV4` (ADR-2026-12-11
Appendix PR B), the same unbounded intermediate preservation extends across CPU, Metal,
GLES, and D3D11 to Local Masks (`#2`, symmetric negative residual `nr = min(extS, 0)`),
Spot Heal (`#3`, Heal mode unclamped), Point Color (`#18`, residual add-back), Selective
Color (`#19`, deltas added to unclamped input), Legacy Sharpening (`#22`), Sharpen v2
(`#23`), Film Optics composite (`#24`, sign-mirrored sRGB transfer while retaining
non-negative proxy extraction and denominator guards), Grain (`#25`), and Output
Sharpening (`#26`); `BasicV3` and earlier remain bit-identical. Final SDR output applies
`preEncodeGamutMap` / quantize as the single `[0, 1]` sRGB clamp (ADR-2026-12-11 D-2 #2).
RGB/HSL conversion follows the standard definition in
[CSS Color](https://www.w3.org/TR/css-color-4/#hsl-to-rgb).

HSL executes in the Metal, GLES or D3D11 photo shader after tone/color and before
chroma filtering, detail and effects. Metal also supports HSL with native DCP
looks; GLES/D3D11 retain their existing CPU-only native-DCP fallback. GPU Auto
uses the complete photo GPU pipeline when available and falls back on failure;
GPU Force requires real platform-GPU success, never a hidden CPU HSL stage.
Identity HSL bypasses exactly. RAW upload caches retain only linear input, not
the current HSL result, so HSL changes do not reuse stale display pixels.

CPU remains the reference. GPU tests compare every HSL axis/channel, mixed
extremes, hue wrap, resized previews and final output within two RGB8 code values.
The combined Metal native-DCP/HSL/effects float test allows 1e-4 for propagated
DCP rounding, while the isolated HSL/effects stage and isolated v4 scene gamut compression / pre-encode
stages stay within 5e-5 across CPU, Metal, GLES, and D3D11 (full-pipeline thresholds remain unchanged,
e.g. GLES BasicV3/FrontEndV4 3e-4). HSL does
not alter exposure metering or camera white balance.

### Automatic Exposure

`sony2fuji_session_estimate_auto_exposure` is an additive, non-rendering operation.
It returns an absolute user EV in [-4,4], not a delta to the current EV. It uses
the selected RAW baseline and camera-space WB, or an explicitly tagged raster
buffer. RAW metering always uses the exact decode, not an interactive proxy or
the embedded preview pixels. The current user EV, LUT, HSL and output adjustments
do not enter the calculation.

The estimator samples at most 256x256 linear-sRGB luminance values, targets a
median of 0.1845 and constrains positive boosts using the 99.5th percentile and a
linear highlight target of 4. It is a bounded starting-point heuristic, not a
scene-understanding algorithm or a promise of unclipped sensor highlights.
All-black/unusable input returns UNSUPPORTED without changing the caller's EV.
The operation does not apply its result to the session. Clients meter off the
UI thread and discard results when the photo or captured settings changed.

### Vignette and Film Grain

`sony2fuji_session_set_photo_effects` adds a versioned configuration without
changing request v2. Amounts default to zero, an exact bypass even if auxiliary
settings are retained. Invalid/nonfinite configuration leaves session state intact.
Clients set the full configuration on every render, including neutral renders.

Vignette Amount spans -100..100: negative darkens, positive lightens. Midpoint
restricts coverage as it increases; Roundness changes a rounded rectangle through
an image-aspect ellipse to a circle. Feather smooths the boundary; Highlights
protects bright areas only for negative Amount. Defaults are 0/50/0/50/0. Controls
reference [Lightroom post-crop vignette](https://helpx.adobe.com/ie/lightroom-classic/desktop/process-and-develop-photos/retouch-photos.html),
not lens correction or Adobe's proprietary rendering styles.

Grain Amount/Size/Roughness span 0..100, defaulting to 0/25/50. Two scales of
normalized interpolated spatial noise share a fixed integer hash. Amplitude
decreases toward black and white. A common RGB delta avoids independent colored
speckles, although final channel clipping can affect saturated colors. Size is
measured in source pixels, not preview pixels. This is a deterministic artistic
approximation, not measured film stock or physical silver-halide simulation.

The stage runs after sharpening and before final resize on CPU, Metal, GLES or
D3D11. Neutral/CUBE output supports every backend; native DCP rendering remains
CPU/Metal only. Active effects use full RAW resolution in default/exact rendering,
including legacy interactive previews. The viewport opt-in below is an
approximation. Off restores the existing early-resize/proxy paths. Auto retains CPU
fallback; Force reports a failure when the platform GPU cannot complete the job.

References considered: [darktable lightness grain](https://docs.darktable.org/usermanual/development/en/module-reference/processing-modules/grain/),
[AOMedia parameterized grain](https://aomediacodec.github.io/afgs1-spec/), and
[IPOL Monte Carlo film grain](https://www.ipol.im/pub/art/2017/192/). None of these
implementations is copied or embedded.

### Denoise keys in editing clients

`detail.denoise.raw_level` is pre-demosaic Bayer FBDD (integer 0/1/2),
not post-render RGB denoising. `detail.denoise.post_rgb` is the separate
post-render RGB amount (0–1). Chroma and wavelet filtering are supported on
raster and non-Bayer inputs; they must not be discarded merely because the
input cannot run FBDD.

Portable adjustment payloads are validated before target adaptation. Unknown
fields, invalid types/ranges, and invalid source declarations remain errors.
A valid denoise value that the client or target cannot execute is ignored with
a paste notice, while other selected edits still apply. In particular, Mac
ignores non-zero FBDD on raster/non-Bayer targets, and iOS ignores non-zero
post-RGB on raster targets. The other SDR client paths that do not model these
keys retain the same ignore-and-notify rule. These client capability limits do
not remove the corresponding core display-buffer RGB stages.

An active desktop AI target ignores all selected traditional denoise fields,
including neutral zero/null values, and keeps its AI flag and saved ordinary
denoise values. Non-neutral ignored values produce a notice. Turning AI off can
therefore restore the previous ordinary denoise settings. AI activation has no
portable transfer field; mobile clients do not represent an active AI target.
Loading native edit records remains separate from cross-photo paste: known
valid dormant values survive persistence, and the existing per-format extension
and version-bound validation rules still apply. Neither an ignored paste field
nor a retained dormant value claims that a filter actually ran.

The field support matrix and executable scenarios are maintained in
[the shared field spec](../../Shared/specs/adjustment-fields-v1.json),
[transfer scenarios](../../Shared/fixtures/adjustment-transfer-scenarios-v1.json),
and [edit records](../../Shared/fixtures/edit-records-v1.json).
Core unsupported requests continue to return `UNSUPPORTED`; GPU Auto/Force
and hardware-only AI failure policies are unchanged.

### GPU Denoising

The existing luma, chroma and coarse strengths remain independently adjustable from
0 to 100. Presets are starting points: stronger noise removal can suppress weak
texture, and lower strengths retain more detail. Turning denoising off or setting
both luma and chroma to zero preserves the input exactly. Insufficient calibration
evidence also leaves the input unchanged.

Denoising runs in linear sRGB before user exposure and LUT evaluation. Version 1
preserves the released SWT sample selection, four-level luma, seven-pixel fine
energy windows, soft thresholds, inverse formula and chroma-only coarse tiling.
Its CPU/Metal/GLES/D3D11 paths retain their existing fallback and Force semantics.

Version 2 uses C5, a six-level edge-aware wavelet (EAW) with separable binomial taps
`[1,4,6,4,1]` applied as a joint 5x5 neighborhood at dilations 1/2/4/8/16/32.
Weights use the normalized opponent-channel distance and
`exp2(-max(0, 0.02 * distance - 9))`. Guide MAD is measured on up to 24 selected
64x64 flat samples. Band MAD and mean squared coefficient energy are global,
independent of tile boundaries. Every band uses soft thresholding. Luma relative
strengths are 1/1/2/2/1/1 with gain 3.5928893089294434; chroma gains are
3.5928893089294434/1/1/1/3.5928893089294434/3.5928893089294434. The coarse control
scales chroma levels 4–6 and does not alter luma.

C5 first collects global statistics, then filters serial 512-pixel tile centers.
Its scratch coefficients are bounded by a tile and sample patches; a complete
output is retained until filtering finishes so failures cannot partially overwrite
the input. The six-level source support is 126 pixels. Variance-aware restoration
adds 12 pixels (the pinned OpenCV float Gaussian at sigma 3), giving a 138-pixel
combined halo. Neighborhoods are clipped only at true image edges; intermediate
levels clamp there rather than at tile seams. Different tile partitions agree
with the independent full-frame C5 reference within floating-point tolerance.

Restoration averages the piecewise inverse at `n - sqrt(v)` and `n + sqrt(v)`,
where `n` is the filtered normalized value and `v` is local residual variance.
This joins the positive and negative branches continuously without clipping
negative or over-white linear RGB. It is a symmetric two-point approximation,
not an exact Gaussian unbiased inverse.

A simple low-noise guard uses the maximum fitted RGB standard deviation at linear
0.18, divided by 0.18. Values at or below 0.02 bypass C5; 0.02–0.04 linearly scale
all strengths; values at or above 0.04 use the selected strengths unchanged.
This is an engineering guard, not camera/ISO calibration. Clipping and unreliable
noise fits can also lead to bypass; it does not establish a universal noise floor.

C5 sample selection, noise-model fitting and band statistics always run on the
CPU. Since `c42850f59` the filter itself runs on the GPU in builds with a Metal,
D3D11 or GLES backend. Auto tries the GPU filter first and falls back to the same
algorithm on the CPU if it fails. Force requires the GPU filter to succeed: an
unsupported GPU, out-of-memory or execution failure is reported as an error, never
replaced by a CPU result, and a build without a GPU backend rejects an active C5
filter request under Force. Off always filters on the CPU.
A skipped filter does not claim GPU work. Legacy SWT and display-chroma GPU
backends remain available; no approximate mobile algorithm shares the C5 identity.

Filtered RAW results use one exact slot and two recent viewport slots, with a
128 MiB retained preview-image budget. Source keys include file identity, RAW
decode settings/quality, the actual decoded baseline EV and viewport dimensions;
baseline EV uses exact float identity, including the mutable embedded-preview
anchor across camera-WB/FBDD transitions. Output matching also requires
the complete denoise options and execution mode. CPU/Auto/Force cannot reuse
each other's filtered results. The small source-analysis cache retains flat
samples, the fitted noise model and calibrated bands across strength changes;
it does not retain full-image coefficients or replace filtering. Legacy coarse-band
analysis remains lazy. C5 caches all six global band statistics together;
its coarse-analysis reuse diagnostic follows reuse of that complete analysis. Source/quality/size changes invalidate
that entry's analysis. Interactive wavelet previews may remain approximations;
final/file requests never reuse viewport results.
Active chroma or photo effects require the exact source-resolution path unless
the caller explicitly opts into the viewport approximation below.

Display-chroma denoising stays after tone/LUT and before sharpening (off by default; as an explicit
ADR-2026-12-11 D-4 Appendix #21 exception until `#782`, its sRGB <-> Lab boundary clamps `[0, 1]`
when enabled). The GPU
completes the source-resolution tone stage, then CPU performs the original
OpenCV Lab conversion and sampled profile estimation. The GPU executes the
three-channel-guide/two-channel-source guided filters with BORDER_REFLECT means;
CPU keeps the original preblur, protection mask, coarse resize/correction and
Lab-to-RGB conversion. GPU rendering resumes detail, effects and
final resize. This deliberate readback preserves OpenCV's LUT-based Lab and
half-pixel/area-resampling semantics; it is not an all-GPU pipeline.

Direct core denoiser calls default to CPU for backward compatibility. Internal
diagnostics distinguish an applied filter from an actual GPU filter. Failed
GPU calls commit no output. RAW originals/cache remain immutable. Legacy LibRaw
FBDD, RAW decoding and file encoding remain CPU operations. GLES/D3D11 share the
same filter graph and formulas, with platform-specific buffer/dispatch adapters.
GLES limits each storage buffer to the driver's block-size limit and preserves
the previous EGL context. All compute jobs are serialized per backend. Effects
and GLES detail process bounded row strips before final resizing; grain hash and
vignette geometry always use full-image coordinates.

`metal_denoise` (or Android's `gpu_filter_tests`) compares individual filters and complete denoisers against
wavelib/OpenCV; `wavelet_render`, `chroma_denoise`, `gpu_photo`, `photo_effects`
and `native_dcp_metal` cover pipeline/backend contracts. Mac
`photo-effects-render.sh RAW LUT wavelet|chroma` tests real RAW CPU/Metal parity,
combined effects, stable exact/interactive rendering and JPEG/16-bit PNG export.

### Profile-Based Lens Correction

Optional Lensfun 0.3.4 correction runs after LibRaw demosaic/highlight handling
but before `rgb_cam` mixes camera channels. Distortion and lateral chromatic
aberration (TCA) share one inverse-coordinate sampling pass. Bilinear sampling
preserves float values through the existing camera matrix and exposure baseline;
WB remains before demosaic. Lensfun supplies coordinates, not the pixel sampler.
Profile vignetting evaluates Lensfun F32 color gain at each sampled, unrotated
source coordinate, before the camera matrix. TCA uses the corresponding channel
coordinate; a fourth camera channel reuses green. It adds no whole-image gain
buffer and does not clip float highlights to display white. Vignetting-only
requests bypass geometry resampling and automatic crop. Aperture metadata and
matching calibration are required; an unavailable calibration remains off and is
reported explicitly. Unknown focus distance uses 1000 meters.
The existing GPU photo pipelines receive corrected working RGB; lens sampling
itself remains on CPU, like RAW decoding.

`sony2fuji_session_set_lens_correction` uses a versioned configuration without
changing request v2. All three corrections default off, an exact no-resampling bypass.
NULL/empty profile ID means automatic matching for each input, never a remembered
resolved lens from another photograph. Multiple matches are reported as ambiguous
and skipped. Manual IDs come from the metadata-only catalog API. Missing camera
crop information, focal length or requested calibration is reported; absent
corrections do not silently become a different algorithm. Four-channel camera
data can use common distortion, but not three-channel TCA.

Known cameras receive a mount-compatible catalog; unknown/ambiguous cameras
receive the full catalog for manual selection, but correction still requires
usable sensor crop information. Inspection reports eligibility for the current
switches; only the post-render report records applied correction and crop scale.

Auto crop defaults on and finds an inscribed zoom covering the full image
perimeter for all three channel maps. Output dimensions and aspect ratio stay
unchanged; field of view decreases. With auto crop off, samples outside the active
image become black, not edge smears or unchecked array accesses. Orientation is
applied once, using unrotated active-image coordinates. Interactive half-size
processing constructs the map at its actual dimensions; an approximate result
cannot serve exact/file requests. Correction switches, manual ID and database
revision join the decoded RAW cache key, so downstream denoise/GPU caches cannot
reuse another lens configuration.

The camera-WB exposure anchor in preview-matching mode uses the same lens
configuration/database identity. Changing the profile or crop settings while
using temperature WB must recompute that anchor, not reuse an uncorrected one.
The RAW lens report is cached with its pixels and restored on RAW cache hits,
including after the session processes a display buffer.

`sony2fuji_session_set_lens_database` explicitly loads an offline DB1 XML file or
directory. Failed loads preserve existing session state. Builds without Lensfun
retain the new C symbols and old request layout, accept disabled configuration,
and reject enabling it with UNSUPPORTED. macOS bundles the unmodified DB snapshot
and dependency notices. JPEG/display inputs are not treated as camera channels.
The mobile metadata path described above calibrates their display pixels explicitly;
callers without that metadata, including current desktop raster adapters, retain
unsupported lens input behavior.

The current JXL DNG SDK path conservatively skips additional lens correction
when successful unpack reports `LIBRAW_WARN_DNG_STAGE3_APPLIED`. This records
actual SDK processing, not merely presence of an opcode list; it does not claim
that every Stage3 list contains a geometry warp. The Stage3 warning bit is cleared
before each open/unpack because LibRaw recycle retains warnings across inputs;
WB reload and a later ordinary/no-Stage3 file must not inherit this state.
Metadata-only inspection does
not claim to have applied SDK operations. Manufacturer-specific embedded lens
models outside that path are not implemented. Defringe, axial CA correction,
Adobe rendering equivalence is
outside this feature.

References: [Lensfun architecture](https://lensfun.github.io/manual/latest/basearch.html)
and [stable combined-coordinate API](https://github.com/lensfun/lensfun/blob/v0.3.4/include/lensfun/lensfun.h.in).

## LUT Contracts

External CUBE/VLT files may use the versioned [native color contract](../../docs/reference/formats/lut-color-contract-v1.md).
It preserves the original table and explicitly handles sRGB, gamma 2.4, V-Log/V-Gamut
and S-Log3/S-Gamut3(.Cine), full/legal ranges, base rendering and interpolation.
Missing colors/reference evidence are blocked. Accepted declarations remain
appearance-unverified. New contracts use CPU, Auto fallback and Force rejection;
the legacy contracts and GPU behavior below remain unchanged.

The generic CUBE library implements standard R-fast storage, DOMAIN_MIN/MAX, float outputs and trilinear interpolation. It does not clamp table values. CPU and GPU normalize the same input domain.

The standalone Android GLES LUT path streams pixel blocks bounded by 16 MiB,
the device's shader-storage limit and its compute dispatch limit. Total image
size does not determine a single GPU dispatch. Upload, dispatch, mapping and
unmapping must all succeed before the staged image is committed. On failure,
Auto applies the CPU LUT to the untouched input; Force returns an error. This
path also serves standalone LUT evaluation or CPU fallback for display-input
looks when the full GPU photo backend is not used. Its bounds do not change client decoder limits or remove host-memory needs.

The PHOTO API is narrower. Supported files declare comments such as:

```text
#Gamma:F-Log2 to PROVIA
#Gamut:F-Gamut to ITU-R BT.709
```

Inputs are `F-Log`/`F-Log2` with `F-Gamut`, or `F-Log2C` with `F-Gamut C`.
Output gamut must be `ITU-R BT.709`. Whitespace, case and punctuation in these
declarations are normalized. F-Log2C uses F-Log2's curve but not its gamut matrix.
The F-Gamut C matrix is derived from the primaries and white in the
[official F-Log2C data sheet](https://dl.fujifilm-x.com/technical-data/F-Log2C_DataSheet_E_Ver.1.0.pdf);
F-Log uses the separate [official F-Log curve](https://dl.fujifilm-x.com/technical-data/F-Log_DataSheet_E_Ver.1.2.pdf).

The nonempty output look name is not allowlisted: custom names such as EKTAR 100
Phuket are accepted as display output. Explicit `F-Log`, `F-Log2` or `F-Log2C`
outputs instead receive Log decoding and neutral display rendering. This makes
technical gamut conversions usable in PHOTO without mistaking Log values for
display RGB. JPEG/PNG outputs are still display-sRGB, never Log intermediates.
Missing/incompatible declarations remain rejected. Display-sRGB creative CUBEs
declare `#Gamma:sRGB to sRGB` and `#Gamut:ITU-R BT.709 to ITU-R BT.709`.
Their input is the neutral display-sRGB result from step 3, not F-Log or scene
linear RGB. CPU, Metal, GLES, and D3D11 all support this path. D3D11 samples
the neutral display result before strength blending, with the same declared
domain and unclamped LUT table values as CPU. HSL retains its
normal post-blend stage and is not baked into these creative tables.
This validates declarations, not the table's actual transfer behavior;
`OutputTransfer` comments are not interpreted. Custom named display LUTs must
match the application's sRGB convention. Generic mathematical CUBE application
remains available through LUTApplicator.

F-Log/F-Log2/F-Log2C inputs and named display or explicit Log outputs are implemented
in the CPU, Metal, GLES and D3D11 photo paths. The GPU receives the same input
gamut matrix and chooses input encoding and output decoding independently.
Auto falls back on backend failure; Force returns an error instead of hiding CPU
execution. GLES detail filters now run before final resize. Strength zero bypasses
look loading.

`FLog2 -> FLog2 BT.709` is a technical color-gamut conversion, not a film simulation. It remains excluded from built-in film pickers but may be imported as a custom look. The experimental `SONY2FUJI_ACES_MODE` switch is superseded by the single float camera-matrix path; it no longer changes rendering.

### Prepared External Looks

The optional offline LUT preparer (`lutools/docs/lut-preparation.md` in git history `079a60a7b`) composes explicitly
declared source transforms into this same native contract. Scene-to-display LUTs
receive no additional neutral curve; display-input creative LUTs receive neutral
rendering before the source transform, and scene-output looks receive it after
output decoding. Signals declare gamut/transfer, scene/display reference and
numeric range separately. Unknown contracts fail rather than weakening the PHOTO
API checks. Prepared output is clipped SDR display-sRGB, with serialized-cube
trilinear sampling error recorded and gated. Legacy canonical CUBEs can pass
through without resampling. Native-compatible Fuji inputs/Log outputs are reported
separately from canonical display CUBEs; direct native import needs no preparation.
The C ABI is unchanged.

DCP adaptation is separate from generic RGB LUT composition. Version 1.1 uses an
explicit D65 ColorMatrix/ForwardMatrix pair to reconstruct a white-relative virtual
source-camera input from already developed common RGB, then applies the profile
look/tone in ProPhoto RGB. The donor matrices never replace the target RAW's own
sensor calibration or WB. Missing/invalid D65 matrices are rejected. Version 1.0 omitted this input adapter and could
produce purple skies; its DCP-derived CUBEs must be regenerated from source.
Profile exposure remains an explicit, recorded linear EV adaptation that can be
disabled. DCP rendering, finite-grid baking and cross-camera accuracy are separate
verification questions; successful CPU/GPU parity alone does not establish color
accuracy or Lightroom equivalence.

Preparer 1.2 adds `.rlook` compilation for the supported DCP subset. The core reads
a bounded versioned package containing the original normalized HSV table, tone
samples and matrices. Double intermediate arithmetic avoids the full-transform
RGB-CUBE approximation; output remains float display-sRGB for the same strength
blend and adjustments. The PHOTO v2 `lut_path` accepts either format, and zero
strength bypasses file loading. Existing CUBE GPU execution is unchanged.

Preparer 1.3 adds single/dual-illuminant D65 HueSatMap calibration before profile
EV and LookTable; LookTable may be absent. `.rlook` v2 stores both tables and v1
remains readable. Missing profile tone requires an explicitly supplied external
curve, not an inferred identity/Adobe curve. New HSM/external-tone profiles that
default to Auto black require an explicit omission policy. Triple-illuminant HSM,
HDR/spatial/RGB stages and full Adobe rendering remain unsupported.

Application DCP import uses one portable C++ compiler through
`sony2fuji_compile_dcp` and `sony2fuji_compile_dcp_with_options`, separate from rendering. The C ABI accepts
bounded input bytes and a source filename and returns an owned RLOOK blob plus
a stable, localized-by-client rejection reason. Release blobs with
`sony2fuji_release_blob`; existing request and image-buffer layouts are unchanged.
All four clients use the same D65 adapter, parser limits and serialization.
The blob and reason pointers are required; initialize the blob to zero or reuse
a previous returned blob. Failure clears both output fields. DCP content
rejection returns `UNSUPPORTED` with a typed reason; invalid API arguments and
allocation failures use `INVALID_ARGUMENT` and `OUT_OF_MEMORY`. `source_name` is
a UTF-8 filename for metadata, not a path used to read or write files. Input
bytes are read-only and limited to 128 MiB; output is limited to 64 MiB.
Automatic import requires an embedded tone curve and explicit
`DefaultBlackRender=None`. The options entry point also accepts a JSON curve
of up to 1 MiB when the embedded curve is missing. An explicit flag can omit
`DefaultBlackRender=Auto`.
Import never substitutes the donor profile for the target RAW calibration/WB,
and it does not enable a new GPU backend or change rendering results. For
scene-linear RAW input calibration with standalone `.dcp` or DNG embedded
profiles (processing version 4, schema v25), see
[camera-input-profile.md](camera-input-profile.md).

Native DCP now runs on Metal, GLES, and D3D11 using the same immutable decoded
stages and float32 arithmetic. CPU double evaluation remains the reference.
Stage nonfiniteness or GPU failure returns to CPU in Auto and fails in Force;
successful GPU execution reports the actual backend. The old CUBE
shader/parameter layout is unchanged.

## Verification Boundaries

### RAW Kelvin White Balance

Request v2 remains ABI-compatible. `SONY2FUJI_WB_TEMPERATURE` is a new RAW-only mode:
`temperature` is 2000-50000 Kelvin and `tint` is -150 to +150. Increasing Kelvin
warms the result; positive tint adds magenta. Gains are calculated in camera space
and passed to LibRaw before demosaic/highlight blending, not applied as an sRGB tint.
Changing these controls invalidates the decoded RAW cache; neutral and film renders
with the same controls share that decode. The session retains unpacked sensor data,
so numeric Kelvin/tint changes do not reopen and unpack the file. Changing the
identification-dependent camera/auto/custom WB mode still reopens it.

`sony2fuji_session_set_interactive_preview` opts PREVIEW+BUFFER requests into
LibRaw half-size processing. An exact cache can serve an interactive request, never
the reverse. FINAL requests and all file outputs ignore the flag. The Mac scheduler
uses viewport-sized proxies during dragging and always submits a settled pass on release.
No post-demosaic RGB tint approximation replaces camera-space white balance.

`sony2fuji_session_set_cancellation_callback` optionally enables cooperative
cancellation for `sony2fuji_process` calls that render into a buffer and for every
FINAL request, including file exports, plus HSL probes. Guided
LUT compatibility previews retain their independent worker lifecycle. The serialized session
worker installs and clears the callback; another thread may update its atomic
signal. Cancellation returns `CANCELLED`, never a partial output buffer or probe,
and cannot enter GPU Auto fallback. Checkpoints cover LibRaw progress, bounded CPU
pixel ranges, resizing and GLES upload/dispatch/readback boundaries. A submitted GPU
dispatch or an individual external-library kernel is not forcibly interrupted;
the next checkpoint skips the remaining stages. Every file encoder writes a staging
file inside the target directory and re-checks cancellation before the atomic
replace, so a cancelled FINAL export keeps an existing destination byte-identical
and removes its staging file.
Publishing replaces the directory entry: permission bits follow the destination
that is being overwritten (otherwise `0666 & ~umask`), but a symbolic link is
replaced by a regular file and extended attributes or ACLs are not carried over.
Existing clients with no callback retain their rendering behavior. Android uses a
generation captured for the entire preview request, so replacing work before JNI
entry also cancels it; cancellation does not change the latest editing parameters.
For the consolidated session serialization, concurrent callback invocation, and
stage-by-stage cancellation contract, see
[processing-concurrency.md](processing-concurrency.md).

`sony2fuji_session_set_viewport_preview` is a separate, default-off session opt-in
for PREVIEW+BUFFER only, without changing request v2. It reduces linear input before
wavelet, tone/LUT, chroma, sharpening and photo effects on CPU/GPU, including active
geometry and nonzero Clarity/Dehaze. Atmosphere retains exact RAW decode and
reuses that cache during dragging; it does not combine atmosphere with half-size
RAW proxies. Its analysis grid and radii derive from the complete source, while
analysis samples and Clarity's fine-detail guard read the reduced working image.
The dehaze cache includes grid-content bits, full-source dimensions and working
dimensions to isolate reduced and complete-source analyses. Requested output
dimensions are computed from the full-resolution
geometry canvas; the reduced source is the smallest proportional integer canvas
whose geometry covers both requested dimensions, capped at the source size.
Final geometry resizing never enlarges a reduced result. Output dimensions and
reported geometry dimensions retain their full-source meaning; requests at or
above the native geometry size remain exact. The immutable RAW cache is sampled directly without first
copying the entire image. Wavelet cache keys include the viewport dimensions and
quality mode; reduced results cannot serve exact requests. GPU Auto fallback
preserves the reduced source, while Force still requires GPU success.
C5 fits its noise model and low-noise strength guard (the same flat-tile estimator
the version 4 capture-sharpening stage uses) from up to 12x12 native
64x64 patches of the immutable source, converting only those patches to linear sRGB. Resizing
therefore cannot hide source noise from this guard. Band statistics and filtering
still use flat patches and pixels from the reduced image; the eight-sample fit
requirement applies to the source patches. The source model is cached with that
viewport's analysis. Requests that do not reduce the source retain the exact path.

Mac fit/zoom previews derive their long edge from the actual photo pane, display
scale and magnification, rounded upward in 64-pixel steps and capped by source
resolution. Window, comparison and panel resizing update this size. With denoise
enabled, continuous layout changes keep the current proxy size until 200 ms of
quiet, then render the latest requested size. Other adjustments can still update
the held proxy. Export stays blocked while this final size is pending; opening
another photo or switching to actual pixels cancels obsolete resize work. Both
numeric edits and settled fit previews opt in; actual-pixel viewing returns to the exact
source-resolution path after dragging ends. Original comparison frames remain
native and immutable. Exports and FINAL requests always ignore the opt-in.
Pixel-radius denoising/sharpening, Clarity/Dehaze and grain appearance in the
viewport are approximations, not export-detail proofs. Inspect them at 100% when settled.
Initial RAW decode, absolute WB reprocessing and legacy FBDD still incur their
CPU costs; this mode does not perform viewport-region RAW decoding.

Windows uses the same physical-pixel demand and quiet resize policy. Its explicit
actual-pixel view remains native when settled; adjustments in that mode use a
bounded 2000-pixel proxy until release. iOS and Android retain their existing
1280/1600-pixel preview ceilings, respectively, and their 100% gesture still
refers to the fixed comparison-preview pixels, not full RAW detail. Mobile pane
resizing and zoom update demand within those ceilings without changing the
comparison geometry. iOS reuses a serialized RAW preview session for denoise
cache hits, while native exports use separate short-lived sessions. Android and
Windows reset both session preview flags for each native/file export. All
clients block export while a denoise resize is pending and preserve original
export dimensions when no explicit export-size cap is selected.

The illuminant xy/Kelvin conversion is adapted from Adobe DNG SDK's Robertson
isotherm implementation. Its copyright and license are retained in
`third_party/Adobe-DNG-SDK-LICENSE.txt` and bundled in the Mac app. Camera calibration
comes from LibRaw's XYZ-to-camera matrix, or DNG ColorMatrix/CameraCalibration and
AnalogBalance with reciprocal-temperature dual-illuminant interpolation.

`sony2fuji_session_get_raw_white_balance` reports the last decoded file's estimated
as-shot Kelvin/tint. It is not an EXIF Kelvin reader or Adobe profile emulation.
Clients convert continuous camera Kelvin/tint to integers using half-away-from-zero rounding, with macOS as the behavioral baseline.
Missing, singular, four-channel, or out-of-range calibrations return UNSUPPORTED;
camera white balance still works. The Mac client disables absolute controls in that
case. As-shot reset uses the original camera gains, not a rounded Kelvin round trip.
Optional embedded-preview exposure matching stays anchored to camera WB, so a user
white-balance edit does not also re-meter the scene.

### Hardware Acceleration

Windows uses a session-owned Direct3D 11 compute pipeline with hardware feature
level 11.0 adapters. It mirrors the CPU order for gamut matrices, exposure,
neutral/F-Log2/LUT blending, tone/color, box-blur-based detail and resizing.
Preview reduction occurs before effects only when sharpening and legacy noise
reduction are zero; FINAL
resizes display output after effects. Immutable RAW uploads are keyed by decode
revision, including interactive/exact quality transitions. LUTs use explicit
trilinear interpolation with their declared domains. `SONY2FUJI_BACKEND_D3D11`
reports completed hardware processing. WARP is excluded. Auto falls back to CPU
on device/resource/dispatch/readback failure; Force returns a processing error.
Windows histogram/clipping statistics remain on CPU for already-read-back pixels.
The C ABI path encoding is UTF-8 on Windows, converted to Unicode for filesystem
access. The request v2 layout is unchanged.

The Metal photo pipeline mirrors CPU operation order: optional preview resize,
input-gamut to linear sRGB, relative WB/exposure, neutral display or F-Gamut/F-Log2
and LUT, strength blend, tone/color, detail, final resize. RAW absolute WB and
highlight reconstruction remain in LibRaw. Auto falls back to the unchanged CPU
reference if Metal cannot render; Force reports an error. Request v2 layout is
unchanged. `sony2fuji_session_get_last_backend` diagnoses the pixel pipeline, not
LibRaw or file encoding. Processing uses row bands with reusable buffers bounded
by 16 MiB and the device's maximum buffer length. Bands preserve global resize
and effect coordinates and include the source rows needed by detail filters and
bilinear sampling. The destination is published only after every band succeeds;
an error in a later band cannot expose partial output or modify the RAW source
used by Auto fallback.

Large-image processing bounds temporary working storage without reducing export
resolution. CPU look blending uses fixed-size blocks; detail filters retain only
original neighboring rows. Internal chroma uses bounded bands. On ARM64, reloadable
Legacy wavelet normalizes in row bands, reconstructs one filter tile at a time from
immutable RAW pixels, and restores in row bands. It retains two full images (the
immutable source and work image) plus bounded tile/band scratch. Every opponent
transform still uses `cv::transform`: the pinned OpenCV 4.12 ARM64 build preserves
rounding for these opponent/inverse transforms across partitions, checked by
bitwise regression (compiler auto-vectorization may still occur). x86 and ARM32 retain the full-frame transform,
filter output and restoration path to preserve the released SIMD/tail rounding;
Legacy calls without an immutable source also use that path. Global statistics,
sampling rules and original filter halos are preserved. The private working image
must be discarded on failure.
The public chroma entry point retains its atomic input-update behavior.

`wavelet_restore` checks ARM64 tile/band transforms bitwise against the full-frame
OpenCV transform; `wavelet_denoise` compares the full Legacy result against the
immutable-source path across tile seams, coarse settings and analysis-cache reuse.
The ARM64 Unix `wavelet_legacy_memory_tests` target is built and run explicitly
(it is excluded from ordinary builds/CTest):
`cmake --build lutools/build-macos --target wavelet_legacy_memory_tests`, then
`lutools/build-macos/wavelet_legacy_memory_tests 4` (or `1` for one OpenCV thread).
It runs 62.9 MP CPU Legacy denoising including the immutable source, requires actual
filtering and an unchanged source, and limits process peak RSS to two RGB float
images plus 1280 MiB of scratch/runtime allowance (including allocator-retained
pages). This core memory regression gate does not guarantee that an entire export
fits every mobile device's memory limit.

Filtered images above the 128 MiB retention budget are not cached. Final/file
renders release large RAW pixel caches, while previews retain one RAW source
for repeated adjustments. Large RAW decoder storage is released after its metadata
is captured. CPU export may take ownership of the evicted RAW image, while preview
renders copy instead so the next preview or the export that follows reuses the
decode; `sony2fuji_session_get_raw_decode_count` counts cache-filling RAW decodes
(half-size proxy and exposure-anchor decodes included) and detects re-decoding.
GPU retains an immutable source until successful completion or CPU
fallback. Metadata remains
available after pixel eviction. This bounds duplicate images, but RAW decoding,
transactional GPU staging and full-resolution output still require host memory.
The iOS adapter serializes use of its preview/export sessions, releases the preview
session before final export, and transfers C output ownership into Swift Data
without a second full-resolution byte copy.

Android uses an OpenGL ES 3.1 compute photo pipeline with the same operation
order and explicit trilinear LUT interpolation. Pointwise processing,
spatial/detail/effects filters, and resizing run on GPU; active geometry
finishes on CPU in Auto and fails in Force.
Source uploads are bounded row bands, and only a reduced linear preview is
cached by RAW decode revision. Native-resolution exports never use that preview.
`SONY2FUJI_BACKEND_GLES` reports actual GPU completion, including neutral renders;
Auto preserves the CPU source when GPU work fails. RAW decoding and encoding
remain on CPU. Physical-device parity and timing are recorded in
`../../docs/archive/verification/android/gpu-verification.md`.

`sony2fuji_analyze_image` returns exact channel-major 256-bin RGB counts and an
optional RGBA clipping mask. Its Auto mode prefers CPU for CPU-resident bytes,
based on measured transfer/synchronization overhead; Force requires Metal. Both
backends use identical bins and clipping criteria.

Legacy non-temperature modes retain relative controls but correct their former
reversed direction: the illuminant response is inverted, so warmer/positive-magenta
directions now match the UI. Existing clients must rebuild the core to receive this
intentional behavior fix; the legacy 6500/0 identity and struct layout are unchanged.

The Mac histogram remains an sRGB output histogram. Its shared linear count scale
and RGB/CMY/gray filled overlaps follow the conventional Lightroom presentation;
it does not claim matching Adobe Develop color-space values or proprietary scaling.

Numerical anchors: F-Log2 black/18%/90% -> approximately 95/400/570 at 10-bit; linear 2 -> 0.64144017. Tests cover super-whites, CUBE domains/order/range, strength continuity, exposure, photo LUT rejection, PNG data/bit depth, native-matrix rejection, RAW exposure linearity, active crop and optional Metal/CPU parity.

Regression checks compare the float result to a separately configured LibRaw WB-before-demosaic reference, validate DNG baseline application, mode-cache isolation and user-EV independence. Neutral tests cover middle-gray invariance and distinguish linear 1/2/4 instead of clipping them all to white. A direct LUT reference proves full-strength film bypasses the neutral display curve. Preview median matching within 0.15 EV is tested only in optional preview mode, not as a definition of correct default exposure. A 512 KiB worker-stack test covers desktop background preview extraction.

Reference sources: [darktable exposure](https://github.com/darktable-org/darktable/blob/release-5.4.0/src/iop/exposure.c), [sigmoid](https://github.com/darktable-org/darktable/blob/release-5.4.0/src/iop/sigmoid.c), and [raw black/white point](https://docs.darktable.org/usermanual/5.6/en/module-reference/processing-modules/raw-black-white-point/). Actual darktable 5.4.0 default JPEGs were exported with isolated configuration for both samples. This is a visual reference, not pixel parity: demosaic, profile, crop and metadata policies differ. An EXR with linear output encoding after sigmoid is display-linear, not a scene-linear intermediate.

Embedded JPEG decoding for preview exposure matching uses the statically built [libjpeg-turbo](../cmake/raw-jpeg.cmake) target (`rawlab_jpeg`), streaming one scanline at a time with DCT downscaling capped at `scale_denom <= 2` (applied when source width and height are both at least 256 px, cutting decoded pixels by 75% and row buffer memory by 50% while preserving sampled median EV within `<= 0.07` EV of full-size decoding on tested samples and within the optional 0.15 EV preview-matching contract). Sampled 128x128 luminance (including valid missing-preview negative hits) is cached per session in an 8-entry LRU keyed by path and file fingerprint (`mtime`, byte size, and POSIX/Win32 file identity); the vendored [stb_image v2.30](https://github.com/nothings/stb/blob/master/stb_image.h) header (retaining its upstream license) lives in `lutools/tests/` and is compiled only by test references; no production target includes it. Preview luminance remains an approximation subject to embedded preview curves, corrupt-JPEG fallback via per-call `longjmp`, and the 64-million-pixel cap.

The bundled Sony ILCE-7CM2 sample has a 7008x4672 active inset within its padded RAW storage; the renderer applies LibRaw's inset crop before demosaic. iOS and macOS must not apply the original EXIF rotation a second time.

Actual cross-brand accuracy requires controlled lighting, exposure/gray and color-chart measurements. Current sample smoke checks prove decoding/rendering, not calibrated Fuji JPEG equivalence. iOS/Android binaries must be rebuilt with the updated core; changing Swift source alone does not update an old xcframework.

### HSL Target Sampling

The additive `sony2fuji_session_create_hsl_probe` creates an immutable CPU
reference snapshot after the complete look, black/white, legacy tone and
vibrance stages, before HSL, grading, chroma/detail and effects. It applies the
same geometry and requested resize as photo output; RAW orientation and lens
processing have already happened and are not applied again by clients. Capture
accepts buffer requests only and must run on the session's serialized worker.
It preserves GPU policy, reported render backend/canvas and reusable large RAW
pixels. The owned snapshot is released with `sony2fuji_hsl_probe_destroy`.

`FINAL` reports `EXACT_CPU`, meaning the CPU reference at the requested output
size. `PREVIEW` reports `PREVIEW_CPU` and inherits the caller's interactive and
viewport approximation; it is not a full-resolution or GPU texture readback.
The RGB values remain display-encoded working sRGB, including finite out-of-range
residuals. H/S/L are hue degrees in `[0,360)` and saturation/lightness in `[0,1]`.
The eight weights are the exact existing HSL smoothstep neighbors, summing to 1.
Spread below `1/255` is too close to gray for selection and produces no weights.

Queries use normalized geometry-result coordinates `[0,1]`, with endpoints at
first/last pixel centers, and bilinear sample the snapshot before hue analysis.
Out-of-range or nonfinite coordinates report `OUTSIDE`; nonfinite sampled RGB
reports `NONFINITE`. Reference panes, wipe-before regions, labels, overlays and
letterboxing must be rejected in the client canvas before submitting a query.

Source/request revisions are caller-owned immutable labels. The core rejects a
query whose labels differ from the snapshot; clients must separately compare
asynchronous results to the current source, accepted frame and editing state.
An old snapshot is not made current by reusing its labels. A gesture freezes its
logical before-HSL values, axis and sample weights once, computes all deltas
from that before-state, and commits once or rolls back without history. Only
the resulting existing 24 HSL values persist; sampling never adds recipe fields.

### Byte Reproducibility on Apple Platforms

A RAW source is expected to render byte-identically across processes for the same
file, recipe, build and machine, HDR JPEG export included, also under concurrent
load. Use RAW inputs for byte-level regression comparisons.

Two Apple paths are reproducible only to within about 2 RGB8 levels on a few
dozen pixels. Core Image switches internal render paths during the first renders
of a process at a load-dependent moment and exposes no option that pins it (#693):

- HDR raster sources read through Core Image on macOS and iOS
  (`hdr_image_apple.mm`, observed with Ultra HDR JPEG), and everything rendered
  from them, SDR output included;
- HDR HEIF export, which is encoded through Core Image.

Compare such outputs after decoding with a tolerance, not by hash. Android,
Windows and Linux decode Ultra HDR JPEG with libultrahdr and libjpeg and HEIF
with the core reader, and do not use this path.
