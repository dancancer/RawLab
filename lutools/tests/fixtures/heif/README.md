# Camera HEIF Fixtures

Computed colour charts written by [`generate-chart.py`](generate-chart.py), which needs `x265`. They contain no camera data. The container follows Sony cameras: a grid primary image, `irot` 90 degrees counter-clockwise, `nclx` 1/13/5 full range and an Exif item. The stored size is 128 × 96, the displayed size 96 × 128.

| File | Command | Use |
| --- | --- | --- |
| `chart-422-10bit.heic` | `generate-chart.py chart-422-10bit.heic --thumbnail padded` | The sample format of a camera HEIF, which the Android system decoder rejects. As in Sony files, the 48 × 36 thumbnail is coded as 64 × 64 without cropping information. |
| `chart-420-8bit.heic` | `generate-chart.py chart-420-8bit.heic --chroma 420 --depth 8 --thumbnail exact` | The same chart in the format that every decoder reads, with a 64 × 48 thumbnail. |

Tests compare the decoded patches with `PATCHES` in the generator. The thumbnails have their patch rows reversed, so tests can tell them from the primary image.
