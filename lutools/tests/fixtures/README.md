# Synthetic DNG Fixtures

`bayer-demosaic.dng` is a generated 128 x 96 RGGB mosaic with a slanted color
edge, fine texture and deterministic noise (seed 50918). It has BlackLevel 64,
WhiteLevel 4095, orientation 1 and non-neutral AsShotNeutral. It is not a photo
or a camera-noise calibration. Native tests compare production output with
independent, explicitly configured LibRaw VNG/DHT processing, including WB
reload, method switching, half-size and FBDD behavior.

Regenerate it with
`python3 lutools/tests/make_demosaic_fixture.py lutools/tests/fixtures/bayer-demosaic.dng`
using NumPy and tifffile (generated with tifffile 2026.10.15). Neither Python
package is required to run the native tests. SHA-256:
`aea0ca151072ed6194f90affb855cd4a2bb45135e3869fb8ef90968619d213cb`.

`linear-jxl.dng` and `linear-uncompressed.dng` contain the same generated
32 x 24 RGB ramp, stored as three-channel 16-bit LinearRaw with orientation 6.
They are not photographs and contain no private metadata. The JPEG XL stream
uses lossless compression; tests compare its decoded pixels with the
uncompressed file, independently of the SDK's decoder.

`linear-jxl-gain.dng` stores the original ramp with a required Stage2 GainMap
opcode multiplying all three planes by 2. `linear-doubled.dng` stores the
independently doubled integer samples without any opcode. This pair verifies
that the SDK applies required opcode lists rather than only decompressing JXL.

`linear-jxl-stage1.dng` contains only a required Stage1 MapTable, mapping each
16-bit sample to its integer half. `linear-halved.dng` contains independently
halved samples without an opcode. `linear-jxl-required-unknown.dng` contains an
unsupported required Stage1 opcode and must fail instead of returning pixels.

`linear-jxl-crop-gain.dng` combines the required Stage2 GainMap with an internal
ActiveArea of (top=1, left=1, bottom=23, right=31), inside the stored 32 x 24
image. `linear-crop-doubled.dng` stores independently doubled samples with the
same ActiveArea and no opcode. Both must produce oriented 22 x 30 output, with
no second crop or shifted pixels.

`linear-jxl-default-crop-gain.dng` and `linear-default-crop-doubled.dng` add
DefaultCropOrigin (1,1) and DefaultCropSize (28,20) within that ActiveArea.
They verify the conversion from storage to Stage2 coordinates and must produce
oriented 20 x 28 output with identical pixels.

`linear-jxl-channel-levels.dng` and `linear-channel-levels.dng` contain the
original ramp with BlackLevel (1024,2048,4096) and WhiteLevel
(32767,49151,65535). `linear-normalized.dng` contains independently calculated
16-bit samples, rounded from `(sample - black) * 65535 / (white - black)`, with
zero black and full white levels. Tests compare the first camera-WB decode
with these samples, require identical camera output after a custom-WB round
trip (also through the C ABI), and compare JXL-to-ordinary decoder reuse with
a fresh ordinary DNG processor. This catches stage flags set too late for
LibRaw identification or left behind when changing decoders.

The native suite also uses the SDK's `DNG_SetSimulateMemoryFull` diagnostic hook
to assert OutOfMemory on initial load, white-balance reload and the C ABI.

`linear-jxl-lens.dng` and `linear-lens.dng` add synthetic camera/lens/focal EXIF
that matches `lenses.xml`, with identical JXL/uncompressed samples.
`linear-jxl-stage3-lens.dng` adds a required Stage3 WarpRectilinear opcode
(one shared plane, radial coefficients 1/-0.08/0/0, zero tangential terms,
center 0.5/0.5). Tests require exact Lens-off/on identity after this actual SDK
warp, including WB reload, while JXL without Stage3 and ordinary DNG must still
apply the synthetic distortion/TCA calibration. Reusing a decoder/session must
not retain the previous input's Stage3 warning or Lens report. These fixtures
are generated data, not lens calibration photographs.

Regenerate with `python3 lutools/tests/make_jxl_fixture.py lutools/tests/fixtures`
using `cjxl` 0.11.1. No encoder is needed to run the native regression tests.

## JPEG-compressed DNG

`jpeg-lossy.dng` is a generated 32×32 RGB gradient, not a camera photo. Its TIFF
container uses DNG 1.4, Compression/PhotometricInterpretation 34892, an identity
color matrix and neutral white balance. The JPEG payload was encoded by stb at
quality 95. It was generated with `jpegDng()` in `raw_format_tests.cpp`; the
in-memory desktop regression independently recreates the same fixture.

Android uses this 3 KiB file to prove that its target-built LibRaw actually
decodes JPEG-compressed DNG, without optional external photos or a large test
asset. It is original RawLab test data under the repository license.

## Local Denoise Evaluation

`denoise-holdout-local.json` declares four independently sourced RAW scenes.
The files remain outside Git under the main workspace's `.cache/shared/`;
the manifest records their SHA-256, download and license URLs, content groups,
and fixed regions. They cover two low-ISO Bayer scenes, a high-ISO X-Trans
interior and a high-ISO Bayer still life. None has a clean reference, so their
variation measurements must not be presented as reconstruction accuracy.

The holdout designation refers to selection after freezing the first candidate,
not perpetual blindness. Once a scene has informed a later algorithm or parameter
change, treat it as regression data and acquire new holdouts for that candidate.
The frequently inspected studio scenes in `denoise-raw-local.json` are tuning
or regression inputs, not independent holdouts. See
`denoise-quality.md` (`lutools/docs/denoise-quality.md` in git history `079a60a7b`) for the runner and reference
registration contract.

## Processing Version References

`processing-wavelet-reference.json` records CPU output from the released
`v0.8.2` binary and the frozen version-2 candidate for the deterministic
`processing_reference_fixture.h` input. Its four intensity bands include
negative, near-black, midtone and over-one values; five strength combinations
cover luma, fine/coarse chroma and mixed filtering. Pixel samples, whole-image
mean/RMS, input/output hashes and binary/source provenance are recorded in the
fixture, rather than generated from the implementation being tested.

`processing_version_tests` checks both profiles and same-input cache isolation.
`processing_session_tests` checks default/invalid setters and profile switches.
`processing_export_probe` is an optional full-resolution RAW export helper;
compile it with `RAWLAB_LEGACY_REFERENCE` against v0.8.2 to compare released
CPU/forced-native-GPU output with the current legacy path. External camera
files and generated full-image exports remain outside Git. These compatibility
checks do not establish image quality or untested GPU-platform parity.

## Edit-JSON Pixel Goldens (W1-8)

`edit-pixel-goldens-v1.json` records deterministic Edit-JSON recipes and expected
RGB8 output metrics (whole-image channel mean/RMS, 4x4 block means, and 16
stratified sample pixels) for both CPU (`SONY2FUJI_GPU_OFF`) and Metal
(`SONY2FUJI_GPU_FORCE`) rendering paths. `edit_pixel_golden` and
`metal_edit_pixel_golden` verify these recipes using synthetic inputs only:

- `bayer-demosaic.dng`, `linear-lens.dng`, and `lenses.xml` (existing synthetic DNG/lens fixtures)
- `golden-flog2-look.cube`: synthetic 5x5x5 F-Log2 / F-Gamut -> ETERNA CUBE LUT
- `golden-srgb-look.cube`: synthetic 5x5x5 sRGB -> sRGB display CUBE LUT
- `golden-dcp-look.rlook`: synthetic v2 compiled DCP look (`RLOOKDCP`)
- `golden-raster.png`: synthetic 32x24 opaque RGB8 PNG for display-referred `raster` recipes

## RAW front-end quality scenes

`raw_frontend_quality` (`lutools/tests/raw_frontend_quality_tests.cpp`) has no
DNG fixtures in this directory. It generates its scenes at run time and writes
them to a per-process temp directory. That directory is removed on every exit
path. The scenes are procedural, not photographs
(`lutools/tests/raw_quality_scenes.h`). They aim at photo-like statistics
rather than demosaic traps:

- zone plates tapered to zero beyond radius 110 px, so local frequency stays
  below about 0.43 cycles/px;
- slanted colour edges and fine lines in chart cells that meet in a 12 px
  raised-cosine band of mid-grey 0.2;
- a value-noise texture with luma detail down to a 4 px lattice and chroma only
  down to 16 px, plus a saturated version of the same luma;
- bright highlight objects, an orange-red sky for exposing to the right (ETTR)
  and a high-ISO noisy texture;
- for v4 capture sharpening (WP2): a 5-degree neutral slanted edge from 0.05 to
  0.5, blurred by an optical Gaussian of sigma 0.5 px and 0.35 px, each clean and
  with the ISO 6400 CFA noise, plus three flat ISO 6400 bands (0.05 / 0.18 / 0.5).

Every scene except the 384 x 384 sharpening scenes is a 256 x 256 uncompressed 16-bit DNG, little-endian with one
strip. Each scene exists as an RGGB CFA and as a LinearRaw ground truth; the
demosaic scenes also have a LinearRaw bilinear baseline. The files carry
ColorMatrix1 `{7374,-2389,-551, -5435,13162,2519, -1006,1795,6552}/10000`,
CalibrationIlluminant1 21 (D65), AsShotNeutral `(0.5, 1.0, 0.7)`, BlackLevel 0,
WhiteLevel 65535 and Orientation 1.

LibRaw highlight blending (`highlight=2`) changes any pixel that is above
balanced white (1.0) after demosaicing. Demosaic and noise scenes stay at or
below 0.85 in white-balanced units, but interpolation overshoot can still cross
1.0. The self-check therefore decodes each of them, and the unclipped
highlight references and the dim ETTR scene that serve as truth for the
highlight metrics, with blending on and off, through AHD, VNG, DHT and AAHD,
and requires identical output. The zone plate peaks
at 0.65 for this reason; at 0.75 VNG overshoot was blended.

Each highlight scene uses a fixed exposure push that clips 15-30% of its CFA
samples. The noise model is `raw' = raw + sqrt(A*raw + B) * N(0,1)` with
`A = (0.02^2 - 0.004^2)/0.18` and `B = 0.004^2`. That is about 2% noise at raw
0.18 with 0.4% read noise, roughly ISO 6400. It is applied to the natural
texture darkened x0.4, with seed 6400. All randomness comes from raw
`mt19937_64` bits with a hand-written Box-Muller transform, so the scenes are
the same on every platform.

Metrics score the unbounded linear sRGB decode through the sRGB curve extended
without a clamp and mirrored for negatives. Super-white over-reconstruction
and out-of-gamut negatives therefore count as error. Non-finite pixels fail the
run.

`raw-frontend-quality-v1.json` holds the bounds. It locks the aggregate v1
(LibRaw AHD) and v3 (VNG) metrics within 3% of values measured with
`raw_frontend_quality_tests --measure` in a macOS arm64 Release build, and it
requires DHT to beat v3 on demosaic error. Noise locks cover chroma and blotch
for v1, and luma, chroma and blotch for v3 (the v3 luma lock was added with v4).
The v3 ETTR saturation loss also has `min: 10`, which documents the known
highlight-blend desaturation (P2). Per-scene numbers for v1 and v3 are reported
but not locked.

`v4` (unreleased, LibRaw AAHD blended per pixel with VNG by the photo's own
noise) must reach a demosaic geomean `rel_mse` and `rel_chroma` of at most
0.8 x the v3 values and beat v3 on `rel_mse`. Its per-scene demosaic `rel_mse`
and its three noise metrics are locked within 3% as regressions, not judged as
budgets. The clean demosaic scenes have no noise to fit (the dual demosaic needs
at least eight flat noise tiles), so v4 decodes them as plain AAHD: v4 is worse
than v3 on three of them, `color_edges` about 3.9x, a known AAHD weakness on
saturated slanted edges, `natural_texture` about 1.08x and `chroma_zone_plate`
about 1.04x. On the ISO 6400 texture the blend takes VNG in the flat, noisy
areas and v4's luma / chroma / blotch error equals v3's within 0.02% (plain
AAHD measured about 1.14x / 1.08x / 1.05x). The relative noise budget is
checked on real-photo crops outside ctest. Every front end also reports
`maze.axis_005/018/050`, the chroma axis anisotropy of the three flat ISO 6400
bands (the maze metric of the dual-demosaic prototype: AAHD's per-pixel
horizontal/vertical choice leaves axis-aligned chroma worms). `vs_v3.maze.axis_ratio`
is v4's mean ratio to v3 over the three bands and is bounded at 1.10; it measures
about 1.00, while plain AAHD measured 3.87 and v1's AHD about 3.5. v4 highlight
and ETTR metrics are reported but not locked until its highlight handling changes.

`v4_detail` is v4 with the WP2 capture-sharpening stage (`raw_detail` on). It is
judged against v4 under `vs_v4`: the slanted-edge MTF50 must rise by at least
15% for both optical blurs (both gains are also locked within 3%), the clean
edges may overshoot or undershoot by at most 5% of the step, and the flat ISO
6400 bands may gain at most 10% luma noise. On the noisy sigma 0.5 px edge the
stage overshoots by about 7.5% (v4 itself shows about 1.7% from noise alone);
that value is locked within 3% as a regression, not a budget. `v4_detail`
demosaic scores against the unsharpened truth are reported only. Use
`--report <path>` to save the JSON report.

The checker rejects unknown keys at every level, empty or non-object entries,
and bounds without `expected`, `min` or `max`. `expected` requires a positive
`rel_tol`, and a bound may also combine it with `min` and `max`. Each ordering
has exactly the string keys `metric`, `better` and `worse`; lower values count
as better.
