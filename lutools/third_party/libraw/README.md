# LibRaw backports and local patches

## Parallel VNG

`vng_parallel.inc` preserves the active-channel integer arithmetic from the
pinned LibRaw 0.22.2 `src/demosaic/misc_demosaic.cpp`. The companion
`cmake/libraw-vng.cmake` inserts it after bilinear interpolation and the VNG
lookup-table construction. It is a local optimization, not an upstream change
or a different demosaic algorithm.

For Bayer filters with more than one available worker (using OpenMP where enabled,
Apple GCD `dispatch_apply_f` on Apple non-OpenMP targets such as iOS, or a bounded
`std::thread` pool on other non-OpenMP targets such as Android), each batch reads an immutable
snapshot of at most 256 output rows plus a two-row halo on each side. The last
four source rows survive into the next batch before any overwritten image
data can be read. Additional storage is bounded by `260 * width * 8` bytes,
not a second full image. The original scalar path remains available with one
worker or for non-Bayer filters. Progress and cancellation run on the calling thread
at the original 256-row boundaries, outside parallel regions.

`vng_parallel_tests.cpp` compares every active channel against fingerprints
captured from the unmodified implementation, including borders, partial batches,
three/four-color Bayer patterns and flat inputs. Separate CTest invocations
select one and four OpenMP workers and check callback order and cancellation.
`raw_decode_benchmark` is an opt-in Release diagnostic: it separates open/unpack,
LibRaw processing, demosaic/mix-green and complete core processing with/without
embedded-preview matching. Differences between separate timing runs are not
reported as exact isolated conversion or preview costs.

The original LibRaw LGPL 2.1 / CDDL 1.0 licensing also applies to the derived
pixel arithmetic. Licenses are supplied and packaged with the pinned dependency.

## Parallel AAHD

`aahd_parallel.inc` preserves the pixel arithmetic of the pinned LibRaw 0.22.2
`src/demosaic/aahd_demosaic.cpp` (`user_qual` 12). The companion
`cmake/libraw-aahd.cmake` inserts it after `struct AAHD`, whose types, thresholds,
YUV coefficients and gamma table it reuses, and calls it first from
`LibRaw::aahd_interpolate()`. It is a local optimization, not an upstream change
or a different demosaic algorithm. Non-Bayer filters keep the original code;
`dcraw_process` only selects AAHD for three-colour Bayer data.

One deliberate difference: upstream sums squared chroma differences in `int`
(`uvdiff` in the homogeneity scatter and `gv`/`gh` in the direction decision). A
difference above 46341 overflows, which is undefined behaviour; the result then
changes with the compiler, optimization level and `-fwrapv`. The local version sums
these squares in 64 bits, so every comparison is mathematically correct. The
floating-point parts (gamma table, YUV, thresholds) stay as upstream wrote them and
may still round differently across architectures; RawLab's CPU pipeline promises
only that the worker count does not change the output. The output is therefore
bit-identical to upstream's single-threaded code with the same 64-bit sums. On the
Sony ILCE-7RM4 ARW and the 21 MP NEF used for benchmarks the fix changes no
pixel; it changes 17 of the 72 synthetic test images (noise and dense defects).

Upstream allocates about 39 bytes of scratch per pixel for the whole image
(two `ushort3` candidates, two `int3` YUV planes, `ndir` and two `homo` planes
plus a four-pixel margin) and runs single-threaded. The local version splits the
image into horizontal bands of 256 core rows. Each band reads 32 rows of original
data above and 16 below and writes back only its core rows. Band geometry depends
only on the image height, never on the worker count, so the output is the same
for 1, 2, 4 or N workers on every platform. `rawlab_libraw_set_aahd_core_rows`
changes the core row count for tests only; a value at least the image height
makes the whole image one band, which the tests use as the reference.

A band does not hold its rows at once. It streams them through a 48-row sliding
window with the same per-pixel layout as upstream: step `t` loads row `t`, and
every pass runs a fixed number of rows behind it (`hide_hots` 2, greens 4,
`rb_hv` 5, `rb_last` 6, YUV 6, `homo` scatter 9, direction decision 13, the three
direction refinements 14/15/16, combine 16). Each pass therefore reads only rows
the previous pass has finished and the next pass has not yet changed, which
reproduces upstream's pass-by-pass order. When the window fills, the last 20 rows
move to the front; the lowest row still read at step `t` is `t - 17`.

Per-pass row reach, used to size the halo:

| Pass | Rows read or written around the output row |
|------|---------------------------------------------|
| `hide_hots` | ±2; updates in place in row order and reads already-updated rows above |
| `make_ahd_greens` | ±2 (vertical candidate reads known colour at ±2, green at ±1) |
| `make_ahd_rb_hv` | ±1 |
| `make_ahd_rb_last` | ±1 (8-neighbourhood) |
| YUV | 0 |
| `homo` scatter | pixel `q` increments `q±1..q±3`; the count at row `r` reads YUV rows `r-4..r+4` |
| direction decision | `homo` 3x3 (±1, hence YUV ±5) and `yuv[1]` ±2 |
| refinement 1 and 2 | ±1 each (checkerboard halves, no in-pass dependency) |
| refinement 3 (`refine_ihv_dirs`) | ±1; updates in place in row order and reads updated rows above |
| combine | 0 |

An output row depends on original rows ±14 (2+2+1+1+4+1+1+1+1). The bottom halo
is exact: both in-place passes only read not-yet-updated rows below, so a band edge
error moves up at most 14 rows. The top edge can also travel down through chains
of in-place updates: a replaced hot/dead pixel (a 16x ratio to its neighbours) can
change the next hot/dead decision one or two rows down, and a refinement flip (all
four neighbours opposite) can enable the next flip. These chains are bounded only
in practice. The 32-row top halo leaves 18 rows beyond the structural 14, so a core
row can differ only after at least 9 linked hot/dead replacements, 18 linked
flips, or an equivalent mix. A residual theoretical caveat remains for adversarial
inputs that chain that many replacements or flips across a band edge.

Measured with reduced halos on 2000x600 images split into 32-row bands, 100 seeds
each of dense defects and sparse hot/dead pixels: a 14-row top halo differs on 5
of 100 dense-defect seeds and 15, 16 and 18 rows on none; a 10-row bottom halo
differs on 31 and 79 seeds, 11 rows on 1 and 5 seeds, 12 and 13 rows on none.
Errors near the limit are rare: on seven 4000x3000 synthetic scenes a 14/14 halo
matched upstream and 10/10 changed 0 to 20 pixels, so telling 13 rows from 14 (or
a 12-row bottom from 14) needs inputs chosen for it.

`channel_maximum` / `channel_minimum` clip `make_ahd_gline` and the red/blue
interpolation. They are computed once over the whole image, with upstream's
initial values and zero-skipping, and shared by every band.

Workers use `rawlab_libraw_parallel_for_each` (OpenMP where enabled, Apple GCD
`dispatch_apply_f` on Apple non-OpenMP targets such as iOS, a bounded
`std::thread` pool elsewhere, or the host hook). Bands run in batches of up to
twice the concurrent band count. Before a batch writes anything, each band's halo
rows are copied (the native colour sample, one `ushort` per pixel). Within a batch
the neighbouring band writes those rows while this band reads them, so reading
`image` directly would be a data race. Across batches it would give the same
values, because combine writes every pixel's native channel back unchanged (hot
and dead pixels are restored there too); the first band of the next batch still
takes its top halo from rows saved before the previous batch was written, so every
band reads original input and does not depend on that combine property. Upstream
AAHD reports no progress inside the interpolation; like the VNG patch, the local
version calls the interpolate callback on the calling thread before each batch,
outside parallel regions, with the first band of the batch counted from 1 and the
band count. A cancellation there throws out of
`dcraw_process` as in upstream VNG: finished bands are demosaiced, later rows are
still raw input, and all scratch is freed.

All scratch is allocated before any pixel is written. Extra memory is bounded by
`P * 48 * (iwidth + 8) * 39` bytes for the windows (`P` = concurrent bands, at
most the worker count) plus `(2P * 48 + 32) * iwidth * 2` bytes of halo
snapshots, independent of the image height.

`aahd_parallel_tests.cpp` uses six scenes (noise, flat, sparse hot/dead pixels,
dark noise with zeros, stripes, dense defects), 2x2 to 511x519 sizes, heights that
are not multiples of 256, partial last bands, multi-batch images, and
three/four-colour Bayer. For each image it computes a single-band reference and
requires the default 256-row bands with 1, 2, 3, 4 and 7 workers to match it bit
for bit, with the expected callback sequence (which also shows the geometry
switch took effect). Two 2000x600 dense-defect images repeat this with 32-row
bands; they catch a top halo of 14 rows or less and a bottom halo of 10 or less
(12/12 alone shows 19 differing pixels), and the test takes about 3 s.
Cancellation is checked at every batch. On Apple arm64 the single-band results
must also match fingerprints of upstream's code with the same 64-bit sums,
generated with Apple clang (identical from `-O0` to `-O3` and with `-fwrapv`);
other platforms print why that check is skipped, since x86_64 or disabled FMA
contraction changes the gamma table's last bits. Separate CTest invocations select
one and four workers. The test needs RawLab-patched LibRaw and is not registered
for a stock system LibRaw.

The original LibRaw LGPL 2.1 / CDDL 1.0 licensing also applies to the derived
pixel arithmetic. Licenses are supplied and packaged with the pinned dependency.

## Panasonic Format-8 multi-row tiles

`cmake/libraw-pana8.cmake` backports upstream LibRaw's multi-row Format-8 tiling
(`4d9bd21acd`, up to a 5x5 grid / 12 tiles with per-tile `top_margin`) and
explicit 6-bit shift masking (`ab3c06a944`) while preserving the released
LibRaw 0.22.2 `pana8_tags_t` ABI layout. Single-row files up to 5 strips use
the existing in-memory `pana8` fields directly; multi-row or >5-tile layouts
(such as Panasonic DC-S1RM2 high-res 4x2 RW2) re-read tags `0x0042`–`0x0048`
from the RW2 IFD inside `panasonicC8_load_raw()`.

Valid layouts beyond the 5x5 / 12-tile Format-8 table throw
`LIBRAW_EXCEPTION_UNSUPPORTED_FORMAT` (`LIBRAW_FILE_UNSUPPORTED` →
`ErrorCode::InvalidFormat`) instead of a generic I/O error; malformed headers,
mismatched packed row offsets, or out-of-bounds strips throw
`LIBRAW_EXCEPTION_IO_CORRUPT`. `pana8_tiles_tests.cpp` checks exact per-pixel
placement across 3x1, 2x2, 4x2, and 4x3 synthetic grids plus unsupported and
corrupt cases.

## Sony ARW6

`sony_arw6.cpp` is backported from LibRaw commit
[`e419de08001de28ae6988ecb22df47e52b9c5eaa`](https://github.com/LibRaw/LibRaw/tree/e419de08001de28ae6988ecb22df47e52b9c5eaa).
It decodes Sony ARW6 / Compressed RAW 2, including tiled streams and partial final rows.
The companion `cmake/libraw-sony-arw6.cmake` backports TIFF dispatch, decoder flags,
ILCE-7M5 identification/crop/color matrix, and the final upstream black/white/linear
maximum correction without changing the released LibRaw 0.22.2 data layout.

The upstream copyright and LGPL 2.1 / CDDL 1.0 dual-license header is retained.
The complete licenses are supplied by the pinned LibRaw source distribution and
packaged alongside the application.

Original upstream SHA-256: `e7dc103273a6680e95ec5f423ac745635b20da9e38c1f49dc18bca1f60de5946`.

Local changes only affect malformed streams:

- Coefficient magnitudes above INT32_MAX are rejected before narrowing, and
  signs use conditional negation instead of an overflowing doubled coefficient.
- Inverse-wavelet, edge-detail and final-green reconstruction compute in 64-bit
  and reject any intermediate value outside int32. Upstream overflows int32 for
  encodable coefficients such as 1073758208 (`hp + hc + 2`, `2 * x`). Final
  sample composition widens before clamping to the 12-bit code range.
- Tiles shorter than 16 rows have no low-frequency row and are rejected before
  reconstruction; upstream reads rows 0 and -1 of an empty plane.

`sony_arw6_bounds_tests.cpp` compiles this file with UBSan on Clang/GCC desktop
builds and drives synthetic containers through `sony_arw6_load_raw()`, from packet
decoding to pixel output. It sweeps large coefficients over every subband, record
and component, plus seeded multi-coefficient combinations, for aligned and
guarded tile heights. CMake registers it when `SONY2FUJI_TEST_LIBRAW_SOURCE`
points at a patched LibRaw source tree, which supplies the internal headers.

`sony_arw6_tests.cpp` uses the linked LibRaw to check dispatch, corrected levels,
well-formed synthetic tiles and refusal of short or out-of-range streams. Both
tests need a RawLab-patched LibRaw (built in this tree, or a prefix carrying
`share/rawlab/libraw-patch.sha256`); a stock system LibRaw skips them. Full pixel
development is tested with an external, unbundled `DSC06333.ARW` via
`SONY2FUJI_TEST_SONY_ARW6`. Sample checks prove decoding and rendering, not a
colorimetric calibration of all Sony cameras.
