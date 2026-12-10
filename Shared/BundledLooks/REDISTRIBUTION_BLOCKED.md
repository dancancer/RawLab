# Bundled Camera Look Redistribution Remains Unconfirmed

Status on 2026-12-10: all 23 Kodak-named `RawLab_look_*_sRGB_v1` LUTs have been
replaced with original, clean-room parametric 33³ tables generated from scratch
by `Shared/generate-cleanroom-kodak-luts.py` under RawLab's project license
(`GPL-3.0-only`), eliminating all G'MIC / Film-Luts third-party table payloads
from `Shared/BundledLooks/`.

Five third-party adapted camera looks (`RawLab_camera_*_sRGB_v1.cube`) still
have UNCONFIRMED redistribution permission:

- `RawLab_camera_contax_nd_std_sRGB_v1` (`Contax ND STD`)
- `RawLab_camera_lumix_s1r_vivid_sRGB_v1` (`Lumix S1R Vivid`)
- `RawLab_camera_pentax_k5_reversal_sRGB_v1` (`Pentax K-5 Reversal`)
- `RawLab_camera_ricoh_gr2_hibw_sRGB_v1` (`Ricoh GR II Hi-BW`)
- `RawLab_camera_ricoh_gr2_vivid_sRGB_v1` (`Ricoh GR II Vivid`)

These five camera looks originate from u/Aggressive-Win-6351's shared files:
<https://www.reddit.com/r/Lumix/comments/1tgii1i/reverseengineering_camera_color_pipelines_instead/>
and <https://drive.google.com/drive/folders/1P6xJW2-x8pFAm6hP8vNdlDe11Pb06DId>.
Some files credit ROGER WANG. Public download, a creator credit, and permission
to use a LUT are not assumed to grant redistribution rights, and adapting a
table's transfer curve does not remove original rights.

Historical authorization record: on 2026-10-16 the repository owner approved
source/development integration with the unconfirmed-permission notice retained,
and on 2026-10-17 authorized formal distribution while retaining this unresolved
risk record. That owner decision is not an original-author license grant. This
file remains an unresolved release-risk marker, not a compile-time or packaging
switch; normal Debug and Release builds are not blocked by its presence, and CI
success is not license clearance.

All 24 Kodak-grouped entries (`EKTAR_100_Phuket_v2_Strong_FLog2_FGamut_65` from
`experiments/ektar100-phuket-v2/generate.py` and the 23 clean-room
`RawLab_look_*_sRGB_v1` looks from `Shared/generate-cleanroom-kodak-luts.py`)
are project-authored `GPL-3.0-only` assets. Concept artwork in `Artwork/` is
original image_gen output with prompts and hashes retained in
`Artwork/generated-*.json`. Manufacturer, camera, and film stock names identify
intended creative looks only; no manufacturer authorship, endorsement, or
measured calibration is claimed.

Remove this marker only after the remaining 5 camera looks either receive
verified redistribution permission or are replaced/removed, updating
`catalog.json`, `adaptation-report.json`, and `NOTICE.md` together.
